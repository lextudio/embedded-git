# embedded-git

A `git` that runs in the process of its caller and needs no installation. [OpenDevelop](https://github.com/lextudio/OpenDevelop) uses it where no
program can be started, or where none is installed: in the browser, on iOS and Android, and on Windows, Linux and macOS.

It is [libgit2](https://github.com/libgit2/libgit2) 1.9.8, unchanged, and a program of about 4,900 lines of C whose commands have the options and the output
of the real git: clone, status, diff, add, commit, pull, push, fetch, merge, branch, switch, checkout, restore, reset, rm, log, show, blame, remote,
submodule, stash, tag, config, init, ls-files, ls-tree, cat-file, rev-parse, for-each-ref, diff-tree, ls-remote,
apply and clean, also in the forms for programs that an IDE's views use (`status --porcelain=v2 -z`, `log --format`, `--pathspec-from-file=-`).
It has no rebase, cherry-pick, revert, hooks, signatures, credential helpers, Git LFS and SSH.
Every address is taken as one of HTTPS that ends with `.git`, also one for SSH; only this machine may use plain HTTP.

## The package

`LeXtudio.EmbeddedGit` is on lextudio's [GitHub Packages](https://github.com/orgs/lextudio/packages).

```csharp
int code = EmbeddedGit.Run("/path/of/a/folder", ["clone", "https://github.com/lextudio/DotUninstall"], new GitHost {
    Write = (text, isError) => Console.Write(text),
    Progress = progress => Console.WriteLine($"{progress.Name}: {progress.Phase} {progress.Done}/{progress.Total}"),
    Input = new MemoryStream(patch), // For a command that reads it, such as apply.
    GetCredential = address => new NetworkCredential("x-access-token", token),
}, cancellationToken);
```

A call blocks its thread until the command ends, and commands run one after the other. The process's current directory does not matter.
Requests go through `HttpClient`.

| Platform | Content |
|---|---|
| `win-x64`, `win-arm64`, `linux-x64`, `linux-arm64`, `osx-arm64`, `android-arm64`, `android-x64` | a library in `runtimes/` |
| `ios-arm64` | a static library, linked into the application by `buildTransitive/` |
| `browser-wasm` | `browser/program.js` and `program.wasm` for a web worker, without .NET |

In a browser the page starts `program.js` as an ES module with a `host`, which `native/git/host.c` describes, puts files into its `FS`, and calls
`callMain(['status'])`. `open` and `read` of the host have to wait for the network, which a worker does with `Atomics.wait`.

Other languages can call `embedded_git_run` of [embedded_git.h](native/git/embedded_git.h).

## Building

```
git submodule update --init
pwsh ./build.ps1 osx-arm64
dotnet test --project tests/LeXtudio.EmbeddedGit.Tests
```

`build.ps1` says what each platform needs. The tests compare with the git of the machine. `node tests/browser.mjs` tests `browser-wasm`.

To publish, change `Version` in the project and push the tag `v<version>`: CI builds every platform, runs the tests on Windows, Linux and in Node, and
pushes the package.

## Moving to another libgit2

There are no changes of ours in `native/libgit2`. Check out another tag there, compare `git2_features.h` and the switches in `build.ps1` with libgit2's
CMake files, and run the tests.

## License

MIT. libgit2 has the [GPL 2 with a linking exception](https://github.com/libgit2/libgit2/blob/main/COPYING), which allows unlimited use of the compiled library
in other programs; the package contains its text.
