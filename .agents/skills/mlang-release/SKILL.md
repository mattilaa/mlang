---
name: mlang-release
description: Prepare and publish an MLang GitHub release, verify its packages, update the wiki, and start the next version. Use when asked to prepare, publish, resume or finish an MLang release, including after the maintainer accepts a release pull request.
---

# Release MLang

[RELEASE_PROCESS.md](../../../RELEASE_PROCESS.md) has the details and recovery
steps. Use an authenticated GitHub CLI and check that `origin` is the MLang
repository. A request to prepare ends with the pull request in step 2. A request
to publish covers all the steps.

Find where the release stands first and continue from there. Check `version.txt`
on `origin/main`, open pull requests, the latest tag and the latest GitHub
release. Never move a published tag.

## Prepare

1. Create `release/X.Y.Z` from `origin/main`. `X.Y.Z` is the version in
   `version.txt`. If that version is already released, finish step 9 of the
   previous release first.
2. Turn the notes at the top of `RELEASE_NOTES.md` into a `# MLang X.Y.Z` section
   that covers `git log vPREVIOUS..origin/main`. List removed or renamed APIs
   under migration notes. Follow the [wiki skill](../mlang-wiki/SKILL.md) to
   regenerate `docs/wiki`. When a dependency changed, update
   `THIRD_PARTY_NOTICES.md` and `licenses/`. Commit, push, and open a pull request
   to `main`.

## Publish after the pull request is accepted

3. Confirm the state with
   `gh pr view NUMBER --json state,mergeCommit,headRefOid`. It must be `MERGED`.
   A pull request that is `CLOSED` was not accepted: stop and ask the maintainer.
   When asked to merge it yourself, wait for CI and use
   `gh pr merge NUMBER --merge --match-head-commit HEAD_SHA`.
4. Record the full `origin/main` SHA and wait for its **Build and Test** push run
   to succeed. If `main` moves, review the new commits and wait for the new SHA.
5. Tag that SHA and push only the tag:

   ```sh
   git tag -a vX.Y.Z SHA -m "MLang X.Y.Z: short summary"
   git push origin refs/tags/vX.Y.Z
   ```

6. Watch the **Release binaries** run for the tag until every job has finished.
   Rerun a failed job for the same tag when the cause is temporary. Otherwise
   report it.
7. Download all the assets into an empty directory and check that:
   - both `.tar.gz` archives, the macOS `.pkg` and their `.sha256` files exist,
     and the checksums match
   - the archives and the installer contain `LICENSE`, `THIRD_PARTY_NOTICES.md`
     and `licenses/`
   - no packaged module is under the GPL: `grep -rl "SPDX.*GPL"` finds nothing
   - `bin/mlang --version` reports `X.Y.Z`. The macOS build needs the current
     Homebrew libraries, so a missing library can mean that the local ones are old.
8. Replace the generated release text with the `RELEASE_NOTES.md` section, using
   `gh release edit vX.Y.Z --notes-file FILE`. Check that the **Publish GitHub
   wiki** job succeeded and that the live wiki shows the new version. If it did
   not, follow the [wiki skill](../mlang-wiki/SKILL.md).

## Start the next version

9. The workflow opens **Bump patch version after vX.Y.Z**. Check that it changes
   only `version.txt`. Merging it is the maintainer's confirmation, so merge it
   only when asked to. Then check that `version.txt` on `origin/main` has the new
   version. If the pull request was closed by mistake, it can be reopened.
10. Report the version, tagged SHA, release URL, CI run, wiki status and the next
    version. Mention that mlacker pins an MLang tag and may need an update.

Delete or replace older releases only when the maintainer asks for it.
