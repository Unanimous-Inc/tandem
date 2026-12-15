# Names and addresses (`dns`)

`dns` asks the system resolver two questions: which addresses a name has, and
which names an address has. `net.resolve` answers the first with Node's
shortcut; `dns` is the namespace-shaped form, and it adds the reverse direction,
the promise forms, and a failure that says why.

```tandem
const addresses = dns.lookup("localhost");     // ["127.0.0.1", "::1"]
const names = dns.reverse("127.0.0.1");        // ["localhost"]
```

| Call | Returns | Notes |
|---|---|---|
| `dns.lookup(host)` | `string[]` | Every A/AAAA address for the name, in the resolver's order. |
| `dns.lookupAsync(host)` | `Promise<string[]>` | The same answer, as a promise. |
| `dns.reverse(address)` | `string[]` | The names the address maps to. `"127.0.0.1"`, `"::1"` and literals are accepted. |
| `dns.reverseAsync(address)` | `Promise<string[]>` | The same, as a promise. |

Both queries run on the worker pool, so a slow resolver does not stall the
event loop: timers, sockets and other coroutines keep running while the query is
in flight, in the blocking form as well as the promise form. Timers and sockets
that are ready while a blocking `dns.lookup` waits still run; only the calling
coroutine waits.

## Failure

A question the resolver cannot answer is an error, not an empty list — an empty
array would read like "this name has no addresses", which is a different fact.
The message leads with the resolver's code, which does not change with the
locale, then the system's description and the name that was asked about:

```
Error: dns.lookup: EAI_NONAME: Name or service not known, no-such-host.invalid
```

`EAI_AGAIN` is the resolver being unreachable or out of time, `EAI_NONAME` is
the name not existing, and `EAI_FAIL` is a broken answer. The blocking form
raises the error where it is called; the promise form rejects with it, so
`try`/`catch` works the same way in both:

```tandem
try {
  dns.lookup("no-such-host.invalid");
} catch (e) {
  println(String(e));   // carries EAI_NONAME
}
```

A reverse lookup of something that is not an address at all fails the same way
rather than returning the input as its own name.

## What this is not

There is no `dns.resolve` for arbitrary record types: MX, TXT and SRV records
are `net.resolveMx`, `net.resolveTxt` and `net.resolveSrv`, which parse the
answer themselves and run on the same pool. `dns` covers the two questions
`getaddrinfo` and `getnameinfo` answer, because those are the two a program
needs to connect to something and to say what it connected to.
