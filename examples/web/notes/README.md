# Notes — the full web framework example

A small server-rendered app on `std/web/app`, the `lib/db` table handle and an
in-memory SQLite connection:

- `views/` holds the layout, the list page and the note detail page.
- `public/` is mounted at `/static`.
- Sessions are server-mode with CSRF on every form post.
- Notes live in a `lib/db` table over `bsqlite.open(":memory:")`; no database
  file or external service is needed, and the data lasts for the process.

## Run

From the repository root:

```sh
bin/tandem run examples/web/notes/main.tdm
```

Open http://127.0.0.1:3000/.

| route | what it answers |
| --- | --- |
| `GET /` | the list page with the create form |
| `POST /notes` | create a note from the form, then `303` to `/` |
| `GET /notes/:id` | one note's detail page, or `404` |
| `POST /notes/:id/delete` | delete a note, then `303` to `/` |
| `GET /api/notes` | all notes as JSON, oldest first |
| `GET /health` | `{ ok, app, notes, requests }` |
| `GET /static/style.css` | the stylesheet from `public/` |

`main.tdm` boots the app from `app.tdm`; `createApp(root)` is exported so the
test cases can start the same routes on an ephemeral port.

The framework contract is in [`docs/web-framework.md`](../../../docs/web-framework.md).
