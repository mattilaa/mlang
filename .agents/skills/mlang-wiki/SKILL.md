---
name: mlang-wiki
description: Regenerate the MLang wiki pages and publish them to the live GitHub wiki. Use when documentation, modules or examples are added, changed or removed, when asked to update the wiki, and as part of every MLang release.
---

# Update the MLang wiki

The live GitHub wiki is a separate repository. Its pages are generated from
`docs/`, `README.md` and `RELEASE_NOTES.md`. Never edit `docs/wiki/` or the live
wiki by hand.

1. Edit the source documents. For a new page, register it in
   `scripts/generate_github_wiki.py`. For a removed page, delete its source and
   its registration there, and search the documentation for remaining links.
2. Run `python3 scripts/generate_github_wiki.py`, review `git diff -- docs/wiki`,
   and commit the sources and generated pages together.
3. Merge to `main` after CI passes. Publish only from an up-to-date `main`.
4. Run `scripts/publish_wiki.sh --dry-run` and check that only the expected
   pages change or disappear. Then run `scripts/publish_wiki.sh`.
5. Run the dry run again. It must report that the wiki is up to date.

## During a release

The release workflow's **Publish GitHub wiki** job does this from `main` after
the assets are uploaded. Confirm that the job succeeded and that the wiki's
release notes show the new version. If it failed, publish with the steps above.
A release is not finished until the wiki is up to date.
