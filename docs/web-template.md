# HTML templates (`std/web/template`)

The web audit (`docs/web-framework-audit.md`) names templating as the next
missing piece after routing: a server-rendered page has to turn Tandem values
into HTML with **escaping on by default**, and a page that is rendered on every
request should be **parsed once**. `std/web/template` is that engine, written
in Tandem and sitting beside `std/web/router`, `std/web/session` and
`std/web/assets`.

It is a module over strings, not a compiler feature: a template is text with
tags that read values from a context. Expressions are paths, not arbitrary
Tandem: compute anything more complex in the handler and pass the result in the
context. That keeps the template language small enough to read at a glance and
keeps every decision in typed Tandem code.

## Syntax

| tag | meaning |
| --- | --- |
| `{{ name }}` | interpolate a value, HTML-escaped |
| `{{{ name }}}` | interpolate a value raw, unescaped |
| `{# any text #}` | comment, emits nothing |
| `{% if name %}` … `{% else if name %}` … `{% else %}` … `{% endif %}` | conditional |
| `{% for item in items %}` … `{% endfor %}` | loop over an array, a Map's values or a string |
| `{% for item, i in items %}` … `{% endfor %}` | the same with a zero-based index |
| `{% include "card" %}` | insert another named template at this point |
| `{% extends "layout" %}` and `{% block content %}` … `{% endblock %}` | template inheritance |
| `{% raw %} … {% endraw %}` | emit the contents with no tag parsing |

A tag that opens a region closes with its matching `{% end... %}`. The body of
`if`, `for` and `block` may contain any other tags; regions nest.

### Why double braces

Tandem already has template literals with `${expr}`, and those interpolate
**without escaping** — which is the right default for code and the wrong one
for HTML. A page template that used a single `{expr}` would collide with the
brace blocks in every inline stylesheet and script, and with the braces people
write around values in prose. `{{ expr }}` is distinct from both, and its
established reading is "insert this value, safely". The triple-brace form
`{{{ expr }}}` for trusted markup follows the same convention: one brace more
says "I meant that literally".

## Escaping

Interpolation escapes five characters, the set that is safe in HTML text and
in both quoted attribute forms:

| character | written as |
| --- | --- |
| `&` | `&amp;` |
| `<` | `&lt;` |
| `>` | `&gt;` |
| `"` | `&quot;` |
| `'` | `&#39;` |

```tandem
import * as tpl from "../std/web/template.tdm";

tpl.escapeHtml("5 < 6 & \"quoted\" 'single'");
// 5 &lt; 6 &amp; &quot;quoted&quot; &#39;single&#39;
```

A value in `{{ … }}` is escaped after it is turned into text. A value in
`{{{ … }}}` is inserted with no change at all; use it only for markup the
program built itself. There is no way to make an interpolated value unescaped
by accident: the default form escapes, and the raw form is visibly different.

## Values and the context

The context is a `Map<string, any>` or a plain object/record. A path starts at
the context and descends through keys:

```tandem
// {{ user.name }} reads ctx.get("user") then that value's "name"
// {{ items[0].title }} reads the first element of "items"
// {{ items.length }} reads the length of an array, string or Map
const ctx = new Map<string, any>();
ctx.set("user", { name: "Ada" });
ctx.set("items", [{ title: "First" }]);
const page = tpl.compile("<h1>{{ user.name }}</h1>");
page.render(ctx);   // <h1>Ada</h1>
```

- A path is names joined by `.`, with optional `[index]` integer subscripts.
  Any other expression is refused when the template is compiled.
- A missing key, an index out of range, or a non-object in the middle of a
  path answers `undefined`. In `{{ … }}` that prints as the empty string, and
  in a condition it is false. Templates therefore render for a context that is
  missing a field, as long as the path itself is well formed.
- `length` answers the element count of an array, the code-point count of a
  string and the entry count of a Map; any other `.length` read looks up a
  key named `length` as usual.
- Interpolation prints a string as is, a number with Tandem's own number
  spelling, `true`/`false` as those words, and `null`/`undefined` as the empty
  string. Any other value is printed with `String`.

## Conditionals

`{% if path %}` reads the value's Tandem truthiness: `false`, `null`,
`undefined`, `0`, `NaN` and the empty string are false; everything else,
including an empty array and an empty object, is true. To test for a
non-empty list write `{% if items.length %}`.

```html
{% if user.active %}
  <p>Welcome back, {{ user.name }}.</p>
{% else if user.name %}
  <p>Your account is waiting for approval.</p>
{% else %}
  <p>Please sign in.</p>
{% endif %}
```

## Loops

`{% for item in list %}` binds each element of an array, each value of a Map
in insertion order, or each code point of a string. `{% for item, i in list %}`
also binds a zero-based number `i`. Loop variables live in a child scope: inner
loops and includes see them, and they do not change the outer context.

```html
<ul>
{% for product, i in products %}
  <li data-i="{{ i }}">{{ product.name }} — {{ product.price }}</li>
{% endfor %}
</ul>
```

A path that is missing or null loops zero times. A value that exists but is
not an array, Map or string is a render-time error naming the value's kind;
guard a value that may be absent with `{% if … %}` or compute the list in the
handler.

## Partials and layouts

`std/web/template` resolves composition at **compile time**, not per render.
`Templates` is a named registry:

```tandem
const templates = new tpl.Templates();
templates.add("layout", "<main>{% block content %}{% endblock %}</main>");
templates.add("card", "<article>{{ title }}</article>");
templates.add("page", "{% extends \"layout\" %}{% block content %}{% include \"card\" %}{% endblock %}");
const page = templates.compile("page");   // parsed once; includes resolved here
page.render(new Map([["title", "Hello"]]));
```

### Includes

`{% include "name" %}` inlines that template's parsed nodes at compile time,
with the current scope: a partial sees the context and any loop variables in
scope where it is included. Includes can include each other; a cycle is
refused at compile time with the names in the loop.

### Inheritance

A template may begin with `{% extends "layout" %}`, before any other tag or
non-whitespace text. The layout places `{% block name %}` … `{% endblock %}`
at each point a page may fill in, optionally with default content. The child
defines top-level `{% block name %}` regions for the ones it overrides; the
most-derived definition wins. Layouts may themselves extend another layout;
the chain is resolved at compile time and the root layout is rendered first.

A child that extends a layout must put all of its content inside blocks:
text or tags outside a block in a child would be silently dropped, so compiling
one is refused with an error naming the stray content. A block the layout does
not declare is refused too, as is a duplicate block name in one template.

## Compile once, render many

`compile(source, name?)` returns a `Template`; parsing happens there and
`render(context)` walks the parsed tree for every call. `Templates.compile(name)`
caches the compiled template, so repeated requests for the same page pay
nothing to parse it again.

```tandem
import * as tpl from "../std/web/template.tdm";
import * as http from "../std/net/http.tdm";

const page = tpl.compile("<h1>{{ title }}</h1>", "home.tdm");
app.get("/", () => http.Response.html(page.render({ title: "Home" })));
```

A `Template` is immutable once compiled and can be kept for the life of the
server. `render` returns a string; building the response is the caller's job.

## Errors

Every refusal is a `TemplateError` with `message`, `code`, `template`, `line`
and `column`. The message follows the house style of
[`docs/diagnostics.md`](diagnostics.md): the location prefix, then what is
wrong naming the construct, then `; ` and how to fix it:

```
page.tdm:4:9: unterminated '{{' tag: expected '}}' before the end of the template; close the tag with '}}'
page.tdm:2:1: unknown tag 'iff'; use if, else if, else, for, include, extends, block, raw or one of the end tags
page.tdm:3:1: unexpected '{% endif %}' with no open 'if'; remove it or add the matching '{% if ... %}'
page.tdm:1:14: include needs a quoted template name (got card); write {% include "card" %}
page.tdm:1:1: template 'layout' is not registered; add it with templates.add("layout", source) before compiling this template
page.tdm:4:5: block 'sidebar' is not defined by layout 'base'; add {% block sidebar %}{% endblock %} to the layout, or rename the block
page.tdm:6:3: loop source 'items' is a number; loop over an array, a Map or a string, or guard it with {% if %}
```

When a template has no explicit name, diagnostics say `<template>`. Syntax
errors are thrown by `compile`; the loop-kind error is thrown by `render`,
using the location of the `for` tag that holds the bad value. Errors thrown
while a target template is being compiled carry that target's name and
location, so a malformed partial is reported where it was written.

## Limits

- Paths only: no arithmetic, comparisons or function calls inside a template.
  A handler computes them and passes named values.
- `if`, `for` and `block` regions may nest at most 128 levels deep; a deeper
  template is refused at compile time with `TPL_SYNTAX`.
- No partial-context syntax beyond the shared scope; an include reads the
  context and loop variables it is included with.
- `render` builds the whole string in memory. Streaming a large page is a
  later concern, and the pieces it would need (an append sink) are already in
  the parsed tree.
- HTML escaping only; attribute-safe URL and JavaScript escaping are the
  caller's job, as in every engine whose values enter URL or script contexts.

## Tests

| case | what it pins |
| --- | --- |
| `tests/cases/2260-template-smoke-render.tdm` | text, escaped and raw interpolation, comments, nested paths, missing keys and the compile-once cache |
| `tests/cases/2261-template-escaping.tdm` | the five escaped characters in text and attributes, numbers, booleans, nullish, and the raw escape's deliberate pass-through |
| `tests/cases/2262-template-loops-and-conditionals.tdm` | loops over arrays, Maps and strings, index binding, nested loops, if/else if/else and Tandem truthiness |
| `tests/cases/2263-template-partials-and-layouts.tdm` | includes sharing scope, extends with block overrides and defaults, chained layouts, and compile-time resolution |
| `tests/cases/2264-template-malformed-tag-error.tdm` | the malformed-tag, unknown-tag, unclosed-region and unknown-partial diagnostics, with their location and fix clause |
