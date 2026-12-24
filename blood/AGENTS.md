This is a Blood workspace (`workspace.blood` + `mfcore/package.blood`).

Run `blood guide` for syntax and laws, `blood guide std` for typed stdlib
signatures, `blood guide packages` for manifests and dependencies.

Rules for this folder:

- No C, no C++ and no FFI shims. Reimplement in Blood.
- `blood test` while editing (edits sync automatically).
- Before finishing: `blood check` and `blood lint` must pass.
- Ports carry parity tests against the C++ behaviour they replace.
- Pin the compiler in `workspace.blood`, not per file.
