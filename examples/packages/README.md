# Package examples

Two packages that show a project graph without a registry:

- `units` is a leaf package.
- `geometry` depends on it by its bare package name (`deps = ["units"]`) and
  imports it by bare name, so the compiler's loader finds the package beside it.

Run the example from the tandem checkout:

```sh
bin/tandem run examples/packages/geometry
bin/tandem pkg examples/packages/geometry
```
