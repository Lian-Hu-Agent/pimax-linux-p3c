# Releasing

Two repositories, two jobs.

| repository | holds | who can read it |
|---|---|---|
| Gitea, `NeoAcheron/pimax-linux` | the real history: every commit, every branch | you |
| GitHub, public | one commit per release | everyone |

The GitHub branch is **generated**. Nothing is developed in it, nothing is merged into it, and a hand
edit there is overwritten by the next release. Its whole purpose is to have a public tree plus a
release page with binaries, without publishing the development history - which carries the reverse
engineering notes, the captures and the audits in `tmp/`, and those stay on the private server.

## What a published release looks like

```
* Release 0.3.0      tree = tag v0.3.0   diff = everything since 0.2.1
* Release 0.2.1      tree = tag v0.2.1   diff = everything since 0.2.0
* Release 0.2.0      tree = tag v0.2.0
```

Each snapshot commit's parent is the previous release's snapshot, so `git show` on it *is* the release
diff, and the public history stays one commit long per release no matter how many commits the release
took privately. The commit body carries the release notes as well, so the diff and the reasons for it
travel together.

What is left out is decided by `.gitattributes` (`export-ignore`): `AGENTS.md`, `docs/CLEANUP.md`,
`.gitea/`, `tmp/` and the publishing script itself. The snapshot is built with `git archive`, which
honours those marks, so adding a private file to the release is one line in that file - not a change to
the publishing script.

## One-time setup

1. **Create the public repository, empty.** Default branch `master`, no README, no licence file - the
   first release writes them. `v0.2.0` and later are force-push-friendly targets, but the repository
   itself must not have branch protection that blocks a plain push.
2. **A credential for the push.** Either one works; the deploy key is narrower, because it reaches
   exactly one repository and nothing else.

   *Deploy key (no token needed, and the route this account has to use):*

   ```bash
   ssh-keygen -t ed25519 -C "pimax-linux release" -f pimax-release-deploy -N ''
   ```

   - public half (`pimax-release-deploy.pub`): GitHub -> repository -> Settings -> **Deploy keys** ->
     Add deploy key, and tick **Allow write access** (unticked, it can only read).
   - private half (`pimax-release-deploy`): Gitea -> repository -> Settings -> Secrets ->
     **`GH_DEPLOY_KEY`**, pasted whole, including the `BEGIN`/`END` lines.

   *Token (if the account has fine-grained tokens):* secret `GH_PUBLISH_TOKEN` with
   `Contents: Read and write` on that repository.

   The workflow picks the token when both are set, and fails with both names when neither is.
3. **In Gitea, on this repository** (optional): variable `GITHUB_REPOSITORY` = `owner/name`. The
   workflow defaults to `NeoAcheron/pimax-linux`, so a missing variable is not a silent no-op.
4. **An act_runner** registered with the Gitea instance, offering the `ubuntu-latest` label. Without it
   the tag push still records the tag, but nothing is published - check the Actions tab, not the tag.

The GitHub side needs nothing configured: it uses the workflow's own `GITHUB_TOKEN` with
`contents: write` to create the release and attach the assets.

Third-party code is pinned as two submodules (nlohmann/json and the OpenVR headers, see `ASSETS.md`).
The snapshot commit carries the gitlinks and `.gitmodules`, so a public clone needs
`--recurse-submodules`, and GitHub's own "Source code (zip/tar.gz)" downloads do not include submodule
content - the workflow checks them out explicitly, and the release tarball is prebuilt, so neither
affects an installer. A public clone that builds from source does need one extra command:

```bash
git clone --recurse-submodules https://github.com/NeoAcheron/pimax-linux
# or, in an existing clone:
git submodule update --init --depth 1
```


## Cutting a release

```bash
# 1. The version lives in one place, plus the changelog section that becomes the notes.
#    CMakeLists.txt: project(pimax_linux VERSION X.Y.Z ...)
#    CHANGELOG.md:   ## X.Y.Z — ...

# 2. Commit and push as usual. The private history stays private.
git commit -am "Release X.Y.Z" && git push

# 3. Tag it with the release notes as the annotation. This is the text that ends up on the release page.
git tag -a vX.Y.Z --cleanup=verbatim -F /path/to/notes.md   # or edit the changelog section into the message
git push origin vX.Y.Z
```

The tag push is the only trigger:

- `.gitea/workflows/publish-release.yml` runs `scripts/publish-github.sh`, which writes the snapshot
  commit on the public `master` and pushes the annotated tag next to it.
- The same job then records the release **in Gitea** through its API: the tag annotation becomes the
  release body, and an "Arch package" line points at the GitHub release. An existing release for the tag is
  left untouched, so re-runs and retries are free.
- `.github/workflows/release.yml` (inside the published tree) runs on that tag: the release gate, the
  package build in `archlinux:base-devel`, then `pimax-linux-X.Y.Z-1-x86_64.pkg.tar.zst` and
  `SHA256SUMS` attached to the GitHub release, with the tag annotation as the release description.

`--cleanup=verbatim` matters: `git tag -a -F` strips every line that starts with `#` by default,
which is precisely the markdown headings of a changelog section and the fence of a code block. A tag
made without it keeps the bullets and loses the structure. The script reads the tag *object* only - a
lightweight tag has no notes, and its commit message is not used as a stand-in.

If the notes are not in the tag, the script falls back to the version's `CHANGELOG.md` section, and the
GitHub workflow does the same. A release with neither gets a one-line note and says so in the log.

### Redoing a release

A published tree can turn out to be wrong - a workflow that cannot run in it, an artifact that does not
install - and the fix belongs in the same version, not in an unrelated bump. Fix it on `master`, then
move the tag onto the fix and push it again:

```bash
git tag -f -a vX.Y.Z -F /path/to/notes.md
git push --force origin vX.Y.Z
```

`publish-github.sh` notices that the public branch tip is a snapshot of *this same* release, drops it
and force-pushes the new snapshot in its place, so the branch still holds one commit per release, and
it moves the tag with it. A tip that is any other release is history and is never rewritten; the
`--force-tag` guard still applies when the tip is not the same version.

## The Releases tab

A pushed tag and a Gitea *release* are different objects: the tag appears under Tags, and a Release is
a record (title, notes, attachment) that points at one. Creating a tag by hand, or pushing one, does
not fill the Releases tab - which is why the workflow creates the record itself, from the same tag
annotation the GitHub release uses.

That means the "New release" button is never needed: cut the tag, and both sides get the same notes. If
a release has to be edited afterwards, edit it in either place; a later run will not overwrite it
(`a release for vX.Y.Z already exists - left untouched`).

The API call uses Gitea's own `GITHUB_TOKEN`, which the runner injects. On an instance configured to
hand out read-only workflow tokens, set `GITEA_RELEASE_TOKEN` instead (a token with `write:repository`
on this repository).

## What SteamVR can see

`vrserver` does not run on the host's filesystem directly. SteamVR starts inside the Steam Linux
Runtime container (`steamrt64` + `pressure-vessel`), which brings its own `/usr` and mounts the host
root at `/run/host`. The container *shares* the host's `$HOME`, `/opt`, `/srv`, `/mnt`, `/media` and
`/var/tmp`; everything else - `/usr` above all - is the runtime's own. A file the driver must read
therefore has to live in a shared directory. A link into `/usr/lib` resolves to nothing:

```
[Info] - Skipping external driver /usr/lib/pimax-linux/driver because it is not a directory
[Info] - /usr/lib/pimax-linux/app/pimax-control.vrmanifest - Unable to read manifest
```

and the driver is skipped with no other complaint. That is why the package installs its payload under
`/opt/pimax-linux`: `pimax-linux-steamvr` symlinks `<SteamVR>/drivers/pimax` to it and registers the
overlay manifest from there, so there is one copy, owned by pacman, and upgrades need no re-run
(`pimax-linux-steamvr --check` reports the link and the registration). Anything a package puts under
`/usr` for the driver to read at runtime will fail the same silent way.

## Trying it without publishing

```bash
# What would be pushed, with the diff and the notes. Nothing leaves the machine.
./scripts/publish-github.sh --tag v0.2.1 --dry-run

# Or against a scratch repository, to see the chained history for real:
git init --bare /tmp/gh-mirror.git
./scripts/publish-github.sh --tag v0.2.0 --remote file:///tmp/gh-mirror.git
./scripts/publish-github.sh --tag v0.2.1 --remote file:///tmp/gh-mirror.git
git -C /tmp/gh-mirror.git log --oneline master
```

The dry run is worth running before the first release of a new version: it is the same code path, and
it prints the exact file-level diff the public repository is about to receive.

## Verifying a published release

```bash
gh release view vX.Y.Z                       # notes + assets
gh release download vX.Y.Z --pattern '*'
sha256sum -c SHA256SUMS                      # the package matches the checksum file
pacman -Qip pimax-linux-X.Y.Z-1-x86_64.pkg.tar.zst | head -12
bsdtar -tf pimax-linux-X.Y.Z-1-x86_64.pkg.tar.zst | grep -c '^opt/pimax-linux/'
```

On the public branch, `git log --oneline` should have exactly one more commit than before, its subject
`Release X.Y.Z`, and `git show --stat` should contain only what actually changed since the previous
release.

## Failure modes, and what to do

Releases are built **for Arch Linux only**, inside an `archlinux:base-devel` container: the artifact is a
pacman package (`pimax-linux-X.Y.Z-1-x86_64.pkg.tar.zst`), produced by `makepkg` from the tag's own
`packaging/aur/PKGBUILD`. There is no portable tarball on purpose - a driver linked against another
distribution's glibc, PipeWire and Qt is a support burden that cannot be reproduced from the release
page. The build job refuses to run when the tag, the PKGBUILD's `pkgver` and the CMake project version
disagree, because a mislabelled package is indistinguishable from the previous release.

| symptom | cause | what to do |
|---|---|---|
| Actions tab shows the publish job red, tag exists | token missing/expired, or `GITHUB_REPOSITORY` unset | fix the secret/variable, re-run the job. Re-running is safe: the script only pushes what changed |
| `the public tree already matches vX.Y.Z` | the tag was retried after a successful push | nothing: the tag is pushed or already correct |
| `tag vX.Y.Z already exists ... at a different commit` | the release is being redone | delete the GitHub release and tag first, then re-run. `--force-tag` exists for the script, and moving a published tag is a deliberate act, not a retry |
| `bsdtar cannot read out/a.pkg.tar.zst out/b.pkg.tar.zst` | makepkg built the `-debug` split package too, and `bsdtar -f a b` reads the second path as a member name | the PKGBUILD sets `options=('!debug')`, so there is one artifact; the listing step reads one file per invocation for the same reason |
| GitHub build fails the identifier scan | a real serial/MAC reached a document | fix the document; that scan is the reason it is in the gate |
| binaries land without notes | lightweight tag (no `-a`) at a version the changelog does not name | re-tag with `-a` and upload the notes with `gh release edit` |
| nothing at all happened | no act_runner offering `ubuntu-latest` | check Gitea's runner list; the workflow is otherwise silent |
| `No publishing credential` in the prepare step | neither `GH_DEPLOY_KEY` nor `GH_PUBLISH_TOKEN` is set | add one; the step names both |
| `Permission denied (publickey)` | the deploy key's public half is missing from the repository, or "Allow write access" was not ticked | fix the key on GitHub; a read-only deploy key authenticates and then cannot push |
| `no GH_TOKEN/GITHUB_TOKEN` then `could not read Username for 'https://github.com'` | the script was invoked without a credential and without `--remote` | not reachable from the workflow any more; a local run needs `--remote` with a URL that authenticates |
| a published tree has no `third_party/` | the publishing script inside an old tag predated the submodule fix | the workflow runs the script from `master` (`git show FETCH_HEAD:scripts/publish-github.sh`), so the tool is always current; re-run the job |
| `Input 'submodules' not supported when falling back to download using the GitHub REST API` | `actions/checkout` could not find `git` inside the container, so it fell back to the REST download | Arch's `base-devel` has no `git`; the workflow installs it in a step *before* the checkout. A fix to the workflow needs a redone release (below) to reach the published tree |
| the public branch has commits that are not releases | a first publish went wrong, or the mirror was edited by hand | `./scripts/publish-github.sh --tag vX.Y.Z --reset` rebuilds the branch from that snapshot with no parent. It discards the public history, so it is only ever a repair |
