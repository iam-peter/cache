#pragma once

#include "links.h"

#include <QJsonObject>

// Jira issues, on the hosts there is an account for. Its accounts are the
// Atlassian ones: Atlassian Cloud signs in with an email and an API token
// (which Confluence reads with too), Data Center with a personal access
// token. Both answer to REST API 2.
//
// The token goes only to the site the account gives for a link (its own
// host, an old address's new site, or for an account of every Atlassian
// site that site), over TLS, and no redirect is followed: a sign-in page
// elsewhere gets nothing.
class JiraResolver : public LinkResolver
{
public:
    explicit JiraResolver(Links *links);

    QString id() const override { return QStringLiteral("jira"); }
    QString name() const override { return QStringLiteral("Atlassian"); }
    bool needsUser() const override { return true; }
    bool handles(const QUrl &url) const override;
    void resolve(const QUrl &url, const Done &done) override;
    void signIn(const Account &account, const QByteArray &token, const SignedIn &done) override;

    // Issues whose text has `query`, on every Atlassian site there is an
    // account for; an issue key also finds that issue. "jira:mine",
    // "jira:sprint", "jira:reported", "jira:watching" and "jira:recent"
    // find the user's own (up to 50 a site), "jira:" and JQL that JQL;
    // a query Jira refuses answers with why. Rows also carry the issue's
    // key, type and priority.
    void search(const QString &query, const Results &done) override;
    // The open issues assigned to the user
    void assigned(const Results &done) override;
    // The JQL a "jira:…" query stands for; empty for text to look for
    static QString jqlFor(const QString &query);

    // An issue as the API gives it, as a link's details
    static LinkInfo infoOf(const QString &key, const QJsonObject &issue);

    // Changing issues, each answered once: whether it worked, why not (or
    // what came of it), and what it found
    using Answer = std::function<void(bool ok, const QString &message, const QVariant &value)>;
    // Where issue `url` can move from its status: [{id, name, to, tone}]
    void transitions(const QString &url, const Answer &done);
    void transition(const QString &url, const QString &transitionId, const Answer &done);
    // Assigned to whoever the account is
    void assignToMe(const QString &url, const Answer &done);
    // A comment from Markdown, as Jira's wiki markup
    void comment(const QString &url, const QString &markdown, const Answer &done);
    // The kinds of issue that can be created in `project` on `site`,
    // sub-tasks aside: [{id, name}]
    void issueTypes(const QString &site, const QString &project, const Answer &done);
    // A new issue; answers with its key as the message and its address
    void create(const QString &site, const QString &project, const QString &typeId, const QString &summary,
                const QString &markdown, const Answer &done);

private:
    // `go` with the account, site and token for `url` (or for `site`)
    void withToken(const QString &url, const QString &site,
                   const std::function<void(const Account &, const QString &, const QByteArray &)> &go,
                   const Answer &done);
    // Issues matching `jql`, at most `most` from each site; issue `key`
    // too if given; with `errors`, why a site refused when none came
    void find(const QString &jql, const QString &key, int most, bool errors, const Results &done);

    Links *m_links;
};
