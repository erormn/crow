import Link from 'next/link';

const features = [
  {
    title: 'Multi-VCS Fetching',
    body: 'Clone from Git (with submodules), Mercurial (--hg), Subversion (--svn), SHA-256 archives, local paths, or system pkg-config.',
  },
  {
    title: '9 Build Backends',
    body: 'Auto-detects CMake (with CMake 4 policy fallback), Meson, Make, Autotools, Perl Configure, Boost.Build (b2), raw C/C++ sources, custom build-command, or header-only.',
  },
  {
    title: 'Global Build Cache',
    body: 'Shares compiled dependency prefixes across projects by OS, compiler, toolchain, and flags hash. Repeat dependency builds drop from minutes to under a second.',
  },
  {
    title: 'Self-Hosting',
    body: 'Written in C++17. Generates build.ninja and compile_commands.json, and builds itself via crow build --release.',
  },
];

export default function HomePage() {
  return (
    <main className="mx-auto flex w-full max-w-5xl flex-1 flex-col justify-center px-6 py-16">
      <div className="mb-10">
        <span className="inline-block rounded-full border border-fd-border bg-fd-muted px-3 py-1 text-xs font-medium text-fd-muted-foreground">
          v0.4.1 · Windows · Linux · macOS
        </span>
        <h1 className="mt-4 text-4xl font-bold tracking-tight sm:text-5xl">
          A package manager and build tool for C/C++
        </h1>
        <p className="mt-4 max-w-2xl text-lg text-fd-muted-foreground">
          Fetch dependencies from Git, Mercurial, Subversion, or archives, compile them in
          parallel, and cache installed prefixes across your machine.
        </p>
        <div className="mt-6 flex flex-wrap gap-3">
          <Link
            href="/docs"
            className="rounded-lg bg-fd-primary px-5 py-2.5 text-sm font-medium text-fd-primary-foreground transition hover:opacity-90"
          >
            Get Started
          </Link>
          <Link
            href="/docs/benchmarks"
            className="rounded-lg border border-fd-border px-5 py-2.5 text-sm font-medium transition hover:bg-fd-accent"
          >
            Benchmarks &amp; Compat
          </Link>
          <a
            href="https://github.com/erorndev/crow"
            target="_blank"
            rel="noreferrer"
            className="rounded-lg border border-fd-border px-5 py-2.5 text-sm font-medium transition hover:bg-fd-accent"
          >
            GitHub
          </a>
        </div>
      </div>

      <pre className="mb-12 overflow-x-auto rounded-xl border border-fd-border bg-fd-card p-5 text-xs leading-relaxed text-fd-card-foreground">
        {`$ crow init my-app && cd my-app
$ crow add https://github.com/raysan5/raylib
$ crow add https://github.com/madler/zlib
$ crow run
[1/2] zlib v1.4 (git) (cmake)              done   (in 0.1s, global cache)
[2/2] raylib 6.2 (git) (cmake)             done   (in 0.1s, global cache)
[build] my-app (debug)                     done   (in 0.4s)`}
      </pre>

      <div className="grid gap-4 sm:grid-cols-2">
        {features.map((f) => (
          <div
            key={f.title}
            className="rounded-xl border border-fd-border bg-fd-card p-5"
          >
            <h2 className="font-semibold">{f.title}</h2>
            <p className="mt-1.5 text-sm text-fd-muted-foreground">{f.body}</p>
          </div>
        ))}
      </div>
    </main>
  );
}
