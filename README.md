# darling-libxpc

[Darling](https://github.com/darlinghq/darling)'s implementation of `libxpc`, the library behind Apple's XPC API for passing messages between processes. It's installed as `/usr/lib/system/libxpc.dylib`.

| Path | Contents |
|---|---|
| `src` | The library, mostly Objective-C |
| `include` | Public and private headers |
| `test` | Tests and the services they talk to |

## Building

This repository is built as part of Darling, where it's the `src/external/libxpc` submodule. See the [build instructions](https://docs.darlinghq.org/build-instructions.html).

## Testing

Configure the Darling build with `-DENABLE_TESTS=ON`. The `test/ctest` submodule has to be checked out:

```sh
git submodule update --init test/ctest
```

Installing Darling then puts `test_libxpc` and a number of `libxpc_test_*` programs in `/usr/libexec`, along with a launchd service that some of them connect to. Restart Darling (`darling shutdown`) so that launchd loads the service, and run the tests inside it:

```sh
darling shell /usr/libexec/test_libxpc
```

`test_libxpc` runs the unit tests. The other programs each check one behavior, and the comment at the top of the source often says what they need. `test/CMakeLists.txt` lists what's built. Some files in `test` aren't part of it.

## Contributing

See [Contributing](https://docs.darlinghq.org/contributing/index.html) for how to submit a pull request.
