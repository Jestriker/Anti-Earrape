# Contributing

Bug reports and ideas are welcome as [issues](https://github.com/Jestriker/Anti-Earrape/issues). For a false alarm or a missed blast, include the app's name, its mode, your sensitivity setting and your Windows version.

Please open an issue before writing code, so we can agree on the change first. By sending a pull request you accept section 5 of the [LICENSE](LICENSE), which lets the owner use and relicense your contribution.

Before you send one:

- `ctest --test-dir build -C Release` passes.
- If you touched `src/engine` or `src/app`, `e2e.exe` passes on a real audio device. It is inaudible and takes about ten minutes. It uses an output that is not your default one, or the one you name in `AE_TEST_OUTPUT`.
- A bug fix comes with a test that fails without it.
