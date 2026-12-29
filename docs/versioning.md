# The version, and what moves which number

`VERSION` at the repository root holds the one version string in this tree:

```
4.13.0
```

The Makefile turns it into `compiler/version.h` and `runtime/version.h`, both
generated and neither committed, so a checkout that has never been built has no
stale copy to report. The compiler answers `tandem --version` with
`tandem <version>` and exits 0; the runtime answers `os.versions.tandem` and
`os.version` with the same string. A release is tagged `v<version>`, so the tag
`v4.12.1` and `VERSION` are the same fact written twice in a place a check can
compare them, and `.github/workflows/release.yml` refuses to publish when they
disagree.

## Rolling release

Tandem is rolling release like Arch: there is no LTS, and the latest release
is the only supported version. An older release may still be installed (for
example with `install.sh --version` or `loki tandem install`), but it is
unsupported — `tandem update` or `brew upgrade tandem` moves the install to
current. The release carries `install.sh`, `SHA256SUMS` and archives for Linux
x86-64, macOS arm64 and macOS x86-64; there is no Windows build and Windows
users run Tandem inside WSL.

## The scheme

Tandem has **no compatibility contract yet**. Nothing here promises that a
program which ran under 4.12.0 runs under 4.12.1, and nothing promises that it
does not. What the numbers do is describe the *shape* of a change, so someone
reading two versions can tell whether they are looking at a repair, a new door,
or a new generation of the language:

| number | moves when | example |
| --- | --- | --- |
| **MAJOR** (`4`) | the language generation changes: a door is removed, an existing name or syntax answers differently by decision rather than by repair, or a program that compiled and ran now does not. | 5.0.0 |
| **MINOR** (`12`) | a door is added: a builtin, a method on an existing object, a module, a syntax form that previously only produced a diagnostic. Every program that ran before still runs and answers the same. | 4.13.0 |
| **PATCH** (`1`) | an answer is repaired, a crash is fixed, or the work is invisible to programs: performance, diagnostics wording, documentation, the test suite. | 4.12.2 |

Two rules make the table usable rather than decorative:

- **A repair is a patch, never a minor.** Deleting an entry from
  `docs/reference-divergences.md` because the runtime now matches JavaScript is
  the clearest patch there is: the surface did not grow, an answer became right.
- **A minor is additive only.** If a change would make a program that already
  ran fail to compile or answer differently, it is not a minor, however small
  the change looks. That is what makes 4.13.x safe to try without reading it
  first — the only thing that can be new is something no program was using.

### What 4.12.2 would be

The next release that only repairs: `Array#sort` stable under ties, `toFixed`
rounding halves the way the reference does, a diagnostic naming the right line,
a benchmark regression fixed, a case added for a hole that turned out not to be
one. Nothing appears that a program could have used and did not have.

### What 4.13.0 would be

The next release that adds a door: `Array#group`, a new `os` method, a module
that did not exist — the shape of the wave that landed `Array#toSorted`,
`Array#with`, `Object.groupBy` and `structuredClone`. No existing answer changes.

## Cutting a release

1. Commit `VERSION`, then everything that belongs to that release.
2. Annotated tag `v<version>` on `main`, from the commit the release describes.
3. The release workflow builds and tests the tagged tree, builds the macOS
   binaries on GitHub's runners, and publishes the GitHub release with the
   assets and their checksums.

The workflow never invents a tag and never moves one: a tag is the release, and
a published version's assets are not replaced under it. A bad tag is answered by
a higher version, not by retagging.
