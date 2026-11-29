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
2. **A GitHub token** with `Contents: Read and write` on that repository. A fine-grained token scoped to
   the one repository is enough.
3. **In Gitea, on this repository**: secret `GH_PUBLISH_TOKEN` = that token, and variable
   `GITHUB_REPOSITORY` = `owner/name` (a secret of the same name also works, for Gitea instances older
   than the variables feature).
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
git tag -a vX.Y.Z -F /path/to/notes.md      # or edit the changelog section into the message
git push origin vX.Y.Z
```

The tag push is the only trigger:

- `.gitea/workflows/publish-release.yml` runs `scripts/publish-github.sh`, which writes the snapshot
  commit on the public `master` and pushes the annotated tag next to it.
- `.github/workflows/release.yml` (inside the published tree) runs on that tag: the release gate, the
  build, the self-test, then a `.tar.xz` attached to the GitHub release, with the tag annotation as the
  release description.

If the notes are not in the tag, the script falls back to the version's `CHANGELOG.md` section, and the
GitHub workflow does the same. A release with neither gets a one-line note and says so in the log.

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
gh release download vX.Y.Z --pattern '*.tar.xz'
tar -tJf pimax-linux-X.Y.Z-linux-x86_64.tar.xz | head
```

On the public branch, `git log --oneline` should have exactly one more commit than before, its subject
`Release X.Y.Z`, and `git show --stat` should contain only what actually changed since the previous
release.

## Failure modes, and what to do

| symptom | cause | what to do |
|---|---|---|
| Actions tab shows the publish job red, tag exists | token missing/expired, or `GITHUB_REPOSITORY` unset | fix the secret/variable, re-run the job. Re-running is safe: the script only pushes what changed |
| `the public tree already matches vX.Y.Z` | the tag was retried after a successful push | nothing: the tag is pushed or already correct |
| `tag vX.Y.Z already exists ... at a different commit` | the release is being redone | delete the GitHub release and tag first, then re-run. `--force-tag` exists for the script, and moving a published tag is a deliberate act, not a retry |
| GitHub build fails the identifier scan | a real serial/MAC reached a document | fix the document; that scan is the reason it is in the gate |
| binaries land without notes | lightweight tag (no `-a`) at a version the changelog does not name | re-tag with `-a` and upload the notes with `gh release edit` |
| nothing at all happened | no act_runner offering `ubuntu-latest` | check Gitea's runner list; the workflow is otherwise silent |
| the public branch has commits that are not releases | a first publish went wrong, or the mirror was edited by hand | `./scripts/publish-github.sh --tag vX.Y.Z --reset` rebuilds the branch from that snapshot with no parent. It discards the public history, so it is only ever a repair |
