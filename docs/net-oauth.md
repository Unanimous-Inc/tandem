# OAuth 2.0 client (`std/net/oauth`)

An OAuth 2.0 client and OpenID Connect relying party: the authorization code
flow with PKCE, the device grant, refresh with rotation, revocation,
introspection, and the call made with the token.

```tandem
import * as oauth from "../../std/net/oauth.tdm";

const github = oauth.Provider.github(clientId, clientSecret, "https://app.example/cb");

// 1. start: keep `auth` in the person's session, send them to auth.url
const auth = oauth.begin(github, { scopes: ["read:user"] });

// 2. callback: the query arrives as code, state (and maybe error)
const tokens = oauth.finish(github, auth, oauth.queryMap(req.query));

// 3. act as the person
const client = new oauth.Client(github, tokens);
const me = await client.api("GET", "https://api.github.com/user");
```

`Provider.github`, `.discord` and `.google` fill in the endpoints; `Provider.discover`
reads an OpenID provider's own discovery document.

## What `begin` and `finish` do

`begin` mints `state` (24 random bytes), a PKCE `verifier` (32 random bytes) and,
on an OIDC provider, a `nonce`, and builds the authorization URL with
`code_challenge = BASE64URL(SHA-256(verifier))` and `code_challenge_method=S256`.

`finish` checks, in this order:

1. **state** in constant time — a callback whose state is not this flow's is
   `state_mismatch`, and the code in it is never spent;
2. an `error` the provider sent, raised as itself (`access_denied`, ...);
3. the **code** is present;
4. the exchange, with `code_verifier`, and the client authenticated the way the
   provider named (`client_secret_post`, `client_secret_basic`, or `none` for a
   public client);
5. an **ID token's claims** when one came back: `exp`, `iat` (five minutes of
   skew), `aud` contains this client id, and `nonce` is this flow's.

### What is not checked, and why

**The ID token's signature.** The runtime has no RS256 and no JWKS fetch. The
token is received over TLS directly from the provider's token endpoint, which is
the case OIDC Core 3.1.3.7 allows TLS to stand for; a token that came from
somewhere else has no business here. Do not feed `verifyIdToken` a token from a
front channel and treat it as verified.

## Grants

| call | does |
| --- | --- |
| `refresh(provider, tokens)` | `grant_type=refresh_token`. **Rotation**: a new `refresh_token` replaces the old one; when the provider sends none, the old one is kept rather than dropped |
| `revoke(provider, token)` | RFC 7009 (`token` + `token_type_hint`). GitHub's shape is its own (`DELETE` on the application's token with HTTP Basic) and is handled |
| `introspect(provider, token)` | RFC 7662; answers the provider's JSON, `active` first. Google's `tokeninfo` is a `GET` and is handled |
| `deviceBegin(provider, scopes)` | RFC 8628: `device_code`, `user_code`, `verification_uri`, `expires_in`, `interval` |
| `devicePoll(provider, device)` | one poll: `done`, `slowDown`, `tokens`, `code`. `authorization_pending` is not an error; `slow_down` widens the interval by five seconds |
| `deviceWait(provider, device, sleep?, onTick?)` | polls until it settles; `sleep` is injected so a test runs the loop without waiting |

## Calling an API

`oauth.Client` holds a token set. `client.api(method, url, options)` adds
`Authorization: <type> <token>`, refreshes an expired token (when one can be
refreshed) before the call, and on a 401 refreshes once and retries. The
`Authorization` header is not sent across an origin change: the runtime's client
strips it on a cross-origin redirect, and this module passes `redirect: 0`.

## Secrets

- The client secret comes from the environment: `provider.useSecretFrom("GITHUB_CLIENT_SECRET")`.
  `requireSecret()` is how a program says it wanted one.
- `TokenSet.describe()`, `Provider.describe()`, `Authorization.describe()` and
  every error message are built without token or secret material, and `toString`
  of a token set is its description. A log line cannot carry a token by accident.
- `scrub(text)` replaces every secret this process has seen with
  `[redacted:<length>]`. It is the belt for text that arrived from elsewhere.
- `finish` and `tokenRequest` raise `OAuthError` carrying the provider's own
  `error` code, never the response body.

## Providers

| provider | PKCE | refresh | revoke | introspect | device | notes |
| --- | --- | --- | --- | --- | --- | --- |
| GitHub | yes | only for apps with expiring tokens | its own `DELETE` | — | yes | `errorInBody`: a failed exchange is a 200 with `error`; converts the form answer when JSON is not offered |
| Discord | yes | rotates | RFC 7009 | — | — | scope separator is `,` |
| Google | yes | `access_type=offline` + `prompt=consent` | RFC 7009 | `tokeninfo` | yes | OIDC: `id_token` with `nonce` |

A provider that is not in the table is a `Provider` with its endpoints set, or
`Provider.discover(issuer, ...)`.
