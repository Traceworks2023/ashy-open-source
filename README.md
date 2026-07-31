# Ashy

A tiny framework for building cross-platform apps. One language, no dependencies, runs everywhere.

```
brain hello

capability main
    procedure
        call print Hello from Ashy!
```

## Why Ashy

- **35KB runtime** — the entire VM fits in 35KB
- **No dependencies** — one C file, compile and run anywhere
- **Web, CLI, API** — same language, same syntax
- **Readable** — no symbols, no brackets, plain words

## Install

```bash
cd runtime
make
sudo make install
```

Builds three tools:
- `win` — run .ashy files directly
- `ashyvm` — run compiled .akf bytecode
- `ashyc` — compile .ashy → .akf binary

## Run your first app

```bash
win examples/cli/hello.ashy
```

## Build a web server

```ashy
brain web_server

capability handle_request
    procedure
        call set 200 =>http_status
        call set text/html =>http_content_type
        call set <h1>Hello</h1> =>http_response_body

capability main
    procedure
        call http_serve 8080 handle_request
```

```bash
win examples/web/server.ashy
# → open http://localhost:8080
```

## Language basics

### Variables

```ashy
call set Hello =>name
call concat Hello COMMA SPACE name =>msg
call print msg
```

### Conditions

```ashy
call eq http_path /home =>is_home
if is_home
    call print You are home
end
```

### Loops

```ashy
call split one,two,three COMMA =>items
each items =>item
    call print item
end
```

### Capabilities (functions)

```ashy
capability greet
    requires name
    procedure
        call concat Hello SPACE name =>msg
        call print msg

capability main
    procedure
        call set Ashy =>name
        call call_cap greet
```

### Compile to bytecode

```bash
win capabilities/compile.ashy goal compile_ashy in=myapp.ashy out=myapp.akf
ashyvm myapp.akf
```

Compiled `.akf` files are tiny — a full app compiles to under 200 bytes.

## Examples

| Example | What it does |
|---------|-------------|
| `examples/cli/hello.ashy` | Print to terminal |
| `examples/cli/greet.ashy` | Accept input, greet by name |
| `examples/cli/counter.ashy` | Count with loops |
| `examples/web/server.ashy` | HTTP server, serve HTML |
| `examples/web/router.ashy` | Multi-route web app |
| `examples/api/json_api.ashy` | JSON API with /health and /hello |

## Built-in capabilities

| Name | Use |
|------|-----|
| `print` | Print to stdout |
| `set` | Assign a value |
| `concat` | Join strings |
| `split` | Split string into list |
| `read_file` | Read a file |
| `write_file` | Write a file |
| `http_serve` | Start HTTP server |
| `eq`, `neq`, `gt`, `lt` | Compare values |
| `and`, `or`, `not` | Logic |
| `add`, `sub`, `mul`, `div` | Math |

## Magic constants

| Name | Value |
|------|-------|
| `SPACE` | ` ` |
| `NEWLINE` | `\n` |
| `EMPTY` | `` |
| `COLON` | `:` |
| `COMMA` | `,` |
| `SLASH` | `/` |
| `TAB` | `\t` |

## Size comparison

| | Size |
|--|------|
| Ashy runtime (`win`) | 53KB |
| Ashy VM (`ashyvm`) | 35KB |
| Hello world binary (C) | 33KB |
| Hello world bytecode (Ashy) | 86 bytes |

## License

Apache 2.0 — see [LICENSE](LICENSE)
