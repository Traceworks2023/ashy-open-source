# Contributing to Ashy

## The one rule

**Write in Ashy, not in other languages.**

New capabilities, examples, and tools must be written in `.ashy` files. The runtime (C source in `runtime/`) is the only exception — and even that is a temporary host until Ashy can fully host itself.

## What we accept

- New `.ashy` capabilities in `capabilities/`
- New examples in `examples/`
- Bug fixes in the runtime C source
- Improvements to the Makefile or build system
- Documentation fixes in `README.md`

## What we do not accept

- New dependencies — Ashy has none and must stay that way
- Python, Node, Ruby, Go, or any other language in the project
- Wrappers around external tools or package managers
- Anything that adds to binary size without a clear reason

## How to contribute

1. Fork the repo
2. Make your change
3. Test it:
   ```bash
   cd runtime && make
   win ../examples/cli/hello.ashy
   ```
4. Open a pull request with a clear description of what changed and why

## Code style for .ashy files

- One capability per logical concern
- Use `requires` to declare inputs clearly
- Use magic constants (`SPACE`, `COMMA`, `NEWLINE`, etc.) — never hardcode whitespace
- Keep capability names lowercase with underscores

## Reporting bugs

Open an issue with:
- The `.ashy` file that caused the problem
- The command you ran
- What you expected vs what happened

## License

By contributing, you agree your changes are licensed under the Apache 2.0 License.
