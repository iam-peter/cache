#include "jiraresolver.h"

#include "markdown.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>

namespace {

// "2026-11-12T10:00:00.000+0100", as Jira writes times
QDateTime parseTime(const QString &text)
{
    QString t = text;
    static const QRegularExpression offset(QStringLiteral(R"(([+-]\d\d)(\d\d)$)"));
    t.replace(offset, QStringLiteral("\\1:\\2"));
    return QDateTime::fromString(t, Qt::ISODateWithMs);
}

QString nameOf(const QJsonValue &value, const char *field = "name")
{
    return value.toObject().value(QLatin1String(field)).toString();
}

} // namespace

JiraResolver::JiraResolver(Links *links)
    : m_links(links)
{
}

bool JiraResolver::handles(const QUrl &url) const
{
    return Links::secure(url) && !Markdown::issueKey(url.toString()).isEmpty()
           && m_links->accountFor(id(), url).has_value();
}

void JiraResolver::resolve(const QUrl &url, const Done &done)
{
    const auto found = m_links->accountFor(id(), url);
    const QString key = Markdown::issueKey(url.toString());
    if (!found || key.isEmpty()) {
        done(std::nullopt, {});
        return;
    }
    const Account a = found->first;
    const QString site = found->second;
    m_links->accounts()->token(a, [this, a, site, key, done](const QByteArray &token) {
        if (token.isEmpty()) {
            done(std::nullopt, QObject::tr("The keychain has no token for %1: sign in again in Settings, Accounts.")
                                   .arg(a.everySite() ? QObject::tr("every atlassian.net site") : a.host));
            return;
        }
        m_links->request(site, a, token,
            QStringLiteral("/rest/api/2/issue/%1?fields=summary,status,issuetype,priority,assignee,reporter,updated")
                .arg(key),
            [site, key, done](int status, const QJsonObject &json, const QString &error) {
                if (status == 200) {
                    LinkInfo info = infoOf(key, json);
                    info.site = QStringLiteral("Jira · %1").arg(site);
                    done(info, {});
                } else {
                    // Said where it was asked: an old address may point to
                    // the wrong site
                    done(std::nullopt, QStringLiteral("%1: %2").arg(site, error));
                }
            });
    });
}

void JiraResolver::signIn(const Account &account, const QByteArray &token, const SignedIn &done)
{
    // Jira's own; a host with only Confluence answers to Confluence's
    const QStringList paths{QStringLiteral("/rest/api/2/myself"), QStringLiteral("/wiki/rest/api/user/current"),
                            QStringLiteral("/rest/api/user/current")};
    auto attempt = std::make_shared<std::function<void(int)>>();
    *attempt = [this, account, token, done, paths, attempt](int i) {
        m_links->request(account.host, account, token, paths.at(i),
            [account, done, paths, attempt, i](int status, const QJsonObject &json, const QString &error) {
                if (status == 404 && i + 1 < paths.size()) {
                    (*attempt)(i + 1);
                    return;
                }
                if (status == 200) {
                    QString who = json.value(QLatin1String("displayName")).toString();
                    if (who.isEmpty())
                        who = json.value(QLatin1String("publicName")).toString();
                    done(true, who.isEmpty() ? QObject::tr("Signed in to %1.").arg(account.host)
                                             : QObject::tr("Signed in to %1 as %2.").arg(account.host, who));
                } else if (status == 401 || status == 403) {
                    done(false, account.user.isEmpty()
                                    ? QObject::tr("%1 didn't take the token. Atlassian Cloud also needs the email it belongs to.")
                                          .arg(account.host)
                                    : QObject::tr("%1 didn't take the email and token.").arg(account.host));
                } else if (status >= 300 && status < 400) {
                    done(false, QObject::tr("%1 sent us to a sign-in page. Is it the Jira or Confluence host?")
                                    .arg(account.host));
                } else {
                    done(false, QObject::tr("Couldn't reach %1: %2").arg(account.host, error));
                }
                *attempt = nullptr; // done: let go of itself
            });
    };
    (*attempt)(0);
}

LinkInfo JiraResolver::infoOf(const QString &key, const QJsonObject &issue)
{
    const QJsonObject fields = issue.value(QLatin1String("fields")).toObject();
    LinkInfo info;
    info.title = issue.value(QLatin1String("key")).toString(key);
    info.summary = fields.value(QLatin1String("summary")).toString();
    const QJsonObject status = fields.value(QLatin1String("status")).toObject();
    info.status = status.value(QLatin1String("name")).toString();
    const QString category = nameOf(status.value(QLatin1String("statusCategory")), "key");
    info.tone = category == QLatin1String("done")            ? QStringLiteral("done")
                : category == QLatin1String("indeterminate") ? QStringLiteral("progress")
                                                             : QStringLiteral("todo");

    const auto add = [&info](const QString &name, const QString &value) {
        if (!value.isEmpty())
            info.fields.append({name, value});
    };
    add(QObject::tr("Type"), nameOf(fields.value(QLatin1String("issuetype"))));
    add(QObject::tr("Priority"), nameOf(fields.value(QLatin1String("priority"))));
    const QString assignee = nameOf(fields.value(QLatin1String("assignee")), "displayName");
    add(QObject::tr("Assignee"), assignee.isEmpty() ? QObject::tr("Unassigned") : assignee);
    add(QObject::tr("Reporter"), nameOf(fields.value(QLatin1String("reporter")), "displayName"));
    const QDateTime updated = parseTime(fields.value(QLatin1String("updated")).toString());
    if (updated.isValid())
        add(QObject::tr("Updated"), QLocale().toString(updated.toLocalTime(), QLocale::ShortFormat));
    return info;
}

QString JiraResolver::jqlFor(const QString &query)
{
    static const QHash<QString, QString> named{
        {QStringLiteral("jira:mine"),
         QStringLiteral("assignee = currentUser() AND statusCategory != Done ORDER BY updated DESC")},
        {QStringLiteral("jira:sprint"),
         QStringLiteral("assignee = currentUser() AND sprint in openSprints() ORDER BY status, updated DESC")},
        {QStringLiteral("jira:reported"),
         QStringLiteral("reporter = currentUser() AND statusCategory != Done ORDER BY updated DESC")},
        {QStringLiteral("jira:watching"),
         QStringLiteral("watcher = currentUser() AND statusCategory != Done ORDER BY updated DESC")},
        {QStringLiteral("jira:recent"),
         QStringLiteral("assignee = currentUser() AND updated >= -14d ORDER BY updated DESC")}};
    const QString q = query.trimmed();
    if (named.contains(q))
        return named.value(q);
    if (q.startsWith(QLatin1String("jira:")))
        return q.mid(5).trimmed();
    return {};
}

void JiraResolver::search(const QString &query, const Results &done)
{
    // "jira:mine" and the like, or JQL of the user's own: as many as a
    // board takes, and why Jira refused a query
    const QString own = jqlFor(query);
    if (!own.isEmpty()) {
        find(own, {}, 50, true, done);
        return;
    }
    QString text = query;
    text.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
    static const QRegularExpression keyLike(QStringLiteral(R"(^[A-Za-z][A-Za-z0-9_]*-\d+$)"));
    const QString key = keyLike.match(query).hasMatch() ? query.toUpper() : QString();
    find(QStringLiteral("text ~ \"%1\" ORDER BY updated DESC").arg(text), key, 8, false, done);
}

void JiraResolver::assigned(const Results &done)
{
    find(jqlFor(QStringLiteral("jira:mine")), {}, 50, false, done);
}

void JiraResolver::find(const QString &jql, const QString &key, int most, bool errors, const Results &done)
{
    struct Search {
        QVariantList results;
        QStringList errors;
        int pending = 0;
        Results done;
    };
    auto search = std::make_shared<Search>();
    search->done = done;
    const auto settle = [search] {
        if (--search->pending > 0)
            return;
        // Why nothing came, when nothing did
        if (search->results.isEmpty()) {
            for (const QString &error : std::as_const(search->errors))
                search->results << QVariantMap{{QStringLiteral("title"), error}, {QStringLiteral("error"), true}};
        }
        search->done(search->results);
    };
    const QString fields = QStringLiteral("summary,status,issuetype,priority");

    search->pending = 1; // until all are asked
    for (const QString &site : m_links->atlassianSites()) {
        const auto found = m_links->accountFor(id(), QUrl(QStringLiteral("https://") + site + QLatin1Char('/')));
        if (!found)
            continue;
        const Account account = found->first;
        const QString host = found->second;
        // Cloud's search is /search/jql; Data Center keeps /search
        const QString path = (Links::atlassianSite(host) ? QStringLiteral("/rest/api/3/search/jql?jql=")
                                                         : QStringLiteral("/rest/api/2/search?jql="))
                             + QString::fromUtf8(QUrl::toPercentEncoding(jql))
                             + QStringLiteral("&maxResults=%1&fields=%2").arg(most).arg(fields);
        const auto add = [search, host](const QJsonObject &issue) {
            const QString k = issue.value(QLatin1String("key")).toString();
            const QString url = QStringLiteral("https://%1/browse/%2").arg(host, k);
            for (const QVariant &r : std::as_const(search->results)) {
                if (r.toMap().value(QStringLiteral("url")) == url)
                    return;
            }
            const LinkInfo info = infoOf(k, issue);
            const QJsonObject f = issue.value(QLatin1String("fields")).toObject();
            QStringList detail{k};
            const QString type = nameOf(f.value(QLatin1String("issuetype")));
            if (!type.isEmpty())
                detail << type;
            detail << host;
            search->results << QVariantMap{{QStringLiteral("title"), info.summary},
                                           {QStringLiteral("key"), k},
                                           {QStringLiteral("detail"), detail.join(QStringLiteral(" · "))},
                                           {QStringLiteral("status"), info.status},
                                           {QStringLiteral("tone"), info.tone},
                                           {QStringLiteral("type"), type},
                                           {QStringLiteral("priority"), nameOf(f.value(QLatin1String("priority")))},
                                           {QStringLiteral("url"), url}};
        };
        search->pending += key.isEmpty() ? 1 : 2;
        Links *links = m_links;
        links->accounts()->token(account, [links, account, host, path, key, fields, errors, search, add,
                                           settle](const QByteArray &token) {
            if (token.isEmpty()) {
                settle();
                if (!key.isEmpty())
                    settle();
                return;
            }
            if (!key.isEmpty()) {
                links->request(host, account, token,
                               QStringLiteral("/rest/api/2/issue/%1?fields=%2").arg(key, fields),
                               [add, settle](int status, const QJsonObject &json, const QString &) {
                                   if (status == 200)
                                       add(json);
                                   settle();
                               });
            }
            links->request(host, account, token, path,
                           [add, settle, errors, search, host](int status, const QJsonObject &json, const QString &error) {
                if (status == 200) {
                    for (const QJsonValue &issue : json.value(QLatin1String("issues")).toArray())
                        add(issue.toObject());
                } else if (errors) {
                    search->errors << QStringLiteral("%1: %2").arg(host, error);
                }
                settle();
            });
        });
    }
    settle();
}

// ---------------------------------------------------------------------------
// Changing issues

void JiraResolver::withToken(const QString &url, const QString &site,
                             const std::function<void(const Account &, const QString &, const QByteArray &)> &go,
                             const Answer &done)
{
    const auto found = m_links->accountFor(id(), QUrl(url.isEmpty() ? QStringLiteral("https://") + site + QLatin1Char('/')
                                                                     : url));
    if (!found) {
        done(false, QObject::tr("No Atlassian account in Settings is for %1.").arg(url.isEmpty() ? site : url), {});
        return;
    }
    const Account account = found->first;
    const QString host = found->second;
    m_links->accounts()->token(account, [account, host, go, done](const QByteArray &token) {
        if (token.isEmpty())
            done(false, QObject::tr("The keychain has no token for %1: sign in again in Settings, Accounts.").arg(host), {});
        else
            go(account, host, token);
    });
}

void JiraResolver::transitions(const QString &url, const Answer &done)
{
    const QString key = Markdown::issueKey(url);
    Links *links = m_links;
    withToken(url, {}, [links, key, done](const Account &account, const QString &host, const QByteArray &token) {
        links->request(host, account, token, QStringLiteral("/rest/api/2/issue/%1/transitions").arg(key),
                       [done](int status, const QJsonObject &json, const QString &error) {
            if (status != 200) {
                done(false, error, {});
                return;
            }
            QVariantList list;
            for (const QJsonValue &v : json.value(QLatin1String("transitions")).toArray()) {
                const QJsonObject t = v.toObject();
                const QJsonObject to = t.value(QLatin1String("to")).toObject();
                const QString category = nameOf(to.value(QLatin1String("statusCategory")), "key");
                list << QVariantMap{{QStringLiteral("id"), t.value(QLatin1String("id")).toString()},
                                    {QStringLiteral("name"), t.value(QLatin1String("name")).toString()},
                                    {QStringLiteral("to"), to.value(QLatin1String("name")).toString()},
                                    {QStringLiteral("tone"), category == QLatin1String("done") ? QStringLiteral("done")
                                                             : category == QLatin1String("indeterminate")
                                                                 ? QStringLiteral("progress")
                                                                 : QStringLiteral("todo")}};
            }
            done(true, {}, list);
        });
    }, done);
}

void JiraResolver::transition(const QString &url, const QString &transitionId, const Answer &done)
{
    const QString key = Markdown::issueKey(url);
    Links *links = m_links;
    withToken(url, {}, [links, key, transitionId, done](const Account &account, const QString &host,
                                                         const QByteArray &token) {
        const QJsonObject body{{QStringLiteral("transition"), QJsonObject{{QStringLiteral("id"), transitionId}}}};
        links->send(host, account, token, "POST", QStringLiteral("/rest/api/2/issue/%1/transitions").arg(key),
                    QJsonDocument(body).toJson(QJsonDocument::Compact),
                    [done](int status, const QByteArray &, const QString &error) {
            // A move whose screen asks for fields (a resolution…) is refused
            // with what it asks for
            done(status == 204 || status == 200, error, {});
        });
    }, done);
}

void JiraResolver::assignToMe(const QString &url, const Answer &done)
{
    const QString key = Markdown::issueKey(url);
    Links *links = m_links;
    withToken(url, {}, [links, key, done](const Account &account, const QString &host, const QByteArray &token) {
        // Who the user is there: Cloud knows people by account id, Data
        // Center by name
        links->request(host, account, token, QStringLiteral("/rest/api/2/myself"),
                       [links, account, host, token, key, done](int status, const QJsonObject &me, const QString &error) {
            if (status != 200) {
                done(false, error, {});
                return;
            }
            const QString accountId = me.value(QLatin1String("accountId")).toString();
            const QJsonObject body = accountId.isEmpty()
                                         ? QJsonObject{{QStringLiteral("name"), me.value(QLatin1String("name")).toString()}}
                                         : QJsonObject{{QStringLiteral("accountId"), accountId}};
            links->send(host, account, token, "PUT", QStringLiteral("/rest/api/2/issue/%1/assignee").arg(key),
                        QJsonDocument(body).toJson(QJsonDocument::Compact),
                        [done](int status, const QByteArray &, const QString &error) {
                done(status == 204 || status == 200, error, {});
            });
        });
    }, done);
}

void JiraResolver::comment(const QString &url, const QString &markdown, const Answer &done)
{
    const QString key = Markdown::issueKey(url);
    const QJsonObject body{{QStringLiteral("body"), Markdown::toJiraWiki(markdown)}};
    Links *links = m_links;
    withToken(url, {}, [links, key, body, done](const Account &account, const QString &host, const QByteArray &token) {
        links->send(host, account, token, "POST", QStringLiteral("/rest/api/2/issue/%1/comment").arg(key),
                    QJsonDocument(body).toJson(QJsonDocument::Compact),
                    [done](int status, const QByteArray &, const QString &error) {
            done(status == 201 || status == 200, error, {});
        });
    }, done);
}

void JiraResolver::issueTypes(const QString &site, const QString &project, const Answer &done)
{
    Links *links = m_links;
    withToken({}, site, [links, project, done](const Account &account, const QString &host, const QByteArray &token) {
        links->request(host, account, token,
                       QStringLiteral("/rest/api/2/issue/createmeta/%1/issuetypes")
                           .arg(QString::fromUtf8(QUrl::toPercentEncoding(project))),
                       [done](int status, const QJsonObject &json, const QString &error) {
            if (status != 200) {
                done(false, error, {});
                return;
            }
            // Cloud lists them as issueTypes, Data Center as values
            QJsonArray types = json.value(QLatin1String("issueTypes")).toArray();
            if (types.isEmpty())
                types = json.value(QLatin1String("values")).toArray();
            QVariantList list;
            for (const QJsonValue &v : std::as_const(types)) {
                const QJsonObject t = v.toObject();
                if (t.value(QLatin1String("subtask")).toBool())
                    continue; // one needs a parent
                list << QVariantMap{{QStringLiteral("id"), t.value(QLatin1String("id")).toString()},
                                    {QStringLiteral("name"), t.value(QLatin1String("name")).toString()}};
            }
            done(true, {}, list);
        });
    }, done);
}

void JiraResolver::create(const QString &site, const QString &project, const QString &typeId, const QString &summary,
                          const QString &markdown, const Answer &done)
{
    QJsonObject fields{{QStringLiteral("project"), QJsonObject{{QStringLiteral("key"), project}}},
                       {QStringLiteral("issuetype"), QJsonObject{{QStringLiteral("id"), typeId}}},
                       {QStringLiteral("summary"), summary}};
    if (!markdown.trimmed().isEmpty())
        fields.insert(QStringLiteral("description"), Markdown::toJiraWiki(markdown));
    const QJsonObject body{{QStringLiteral("fields"), fields}};
    Links *links = m_links;
    withToken({}, site, [links, body, done](const Account &account, const QString &host, const QByteArray &token) {
        links->send(host, account, token, "POST", QStringLiteral("/rest/api/2/issue"),
                    QJsonDocument(body).toJson(QJsonDocument::Compact),
                    [host, done](int status, const QByteArray &answer, const QString &error) {
            const QString key = QJsonDocument::fromJson(answer).object().value(QLatin1String("key")).toString();
            if (status != 201 || key.isEmpty())
                done(false, error, {});
            else
                done(true, key, QStringLiteral("https://%1/browse/%2").arg(host, key));
        });
    }, done);
}
