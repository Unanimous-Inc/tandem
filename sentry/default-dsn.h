// Tandem: the DSN the shipped binary reports to.
//
// This is ordinary source configuration, not a secret, and it is committed on
// purpose. A Sentry DSN is a write-only ingest key: it can add events to one
// project and it can do nothing else -- it cannot read an event, read a
// setting, or change the account. Sentry's own clients embed one in every
// shipped app, and a DSN that is not in the shipped binary is a DSN that
// reports nothing.
//
// The boundary is what the key can *do*, and it is the reason the next reader
// must not "fix" this line: an auth token, a read-scoped API key, an org token
// or anything that can pull data or change the account never belongs in a
// repository, and this is not that. Containment for the abuse an embedded key
// invites is the rate limit in `report_rate_ok` (main.c) and the project's own
// quota, not secrecy.
//
// `dsn` in ~/.config/tandem/sentry.conf and TANDEM_SENTRY_DSN override it.
#ifndef TANDEM_SENTRY_DEFAULT_DSN
// The tandem project's DSN. This line is what makes a shipped binary report
// without anyone configuring it, and an empty value is the one state that
// reports nothing: a build with no DSN here is present but inert.
#define TANDEM_SENTRY_DEFAULT_DSN ""
#endif
