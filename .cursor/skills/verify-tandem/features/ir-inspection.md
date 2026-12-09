# IR and assembly inspection

`bin/tandem ir FILE.tdm` prints the generated LLVM IR; `bin/tandem asm
FILE.tdm` prints the target assembly.

## Sub-features

- IR: function definitions, runtime declarations, globals, annotation tables.
- Assembly: what clang produces for the target.

## How to get to it (user POV)

`bin/tandem ir examples/01-hello.tdm | head`

## Driving it with the tandem CLI

```sh
bin/tandem ir examples/01-hello.tdm > /tmp/verify-tandem-ir.txt 2>&1
grep -q "define i64 @tandem_entry" /tmp/verify-tandem-ir.txt && echo "entry present"
grep -q "target triple" /tmp/verify-tandem-ir.txt && echo "triple present"
bin/tandem asm examples/01-hello.tdm | head -3
```

## Gotchas

- `ir` does not run the program; a program with a run-time error still prints
  IR fine. Use `run` for behaviour.
- The IR is an implementation detail: assert on stable facts (the entry
  function exists, a construct lowered to a call) rather than exact text.
