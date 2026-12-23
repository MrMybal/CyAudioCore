# Documentation authoring

The public manual is `Documentation/Documentation.html`. Distribute its complete
folder. This workspace contains English originals, French translations, copied
license notices and the generation configuration; it is not part of the reader.

Use Node.js 22+ and the official CyDoc source/package recorded in `toolchain.json`.
CyDoc is a documentation dependency, separate from the audio SDKs. No npm registry
package name is assumed to be the official distribution.

From that CyDoc checkout, build and package it using its own documented commands,
then install the resulting archive into this private generation environment:

```sh
npm install --prefix .CyDocBuild/internal/build /absolute/path/to/cydoc-0.2.0.tgz marked@17.0.6 prismjs@1.30.0 esbuild@0.25.12
node .CyDocBuild/build.mjs
node .CyDocBuild/build.mjs --check
node .CyDocBuild/verify-export.mjs
```

Use the real archive path. The wrapper checks the recorded generator bytes before
running its CLI. Both commands generate the export; `--check` is not read-only.
After the CLI succeeds, the wrapper sets the entry HTML title, default language,
description and bilingual JavaScript notice for CyAudioCore. It retains the
upstream reader and classic local bootstrap unchanged.
The source pin is CyDoc **0.2.0**, commit
`9837f815cdaa67e3206f68e15d04f4700f040dbf` on `main`:
[source and guides](https://github.com/MrMybal/CyDoc/tree/9837f815cdaa67e3206f68e15d04f4700f040dbf/ai).
Build a clean copy of that commit inside `internal/build/` before packaging; do
not build in a neighboring project's checkout. The archive and executable-file
hashes in `toolchain.json` record the resulting local toolchain. Only `graph` is
enabled; static diagrams need no optional module and Three.js is not shipped.
CMake neither installs this tooling nor invokes Node/npm or downloads anything.
Only the complete `Documentation/` export is installed with the audio package.

Edit `manual/en` first and then translate every page under `manual/fr`. Preserve
page IDs, explicit heading anchors and parent IDs. Increment `revision` and update
the French `sourceRevision` when the translation catches up. Use `doc:page#anchor`
for internal links. Keep audit reports and working notes outside both content roots.
Use matching `previous`/`next` destinations in both languages for learning paths;
an empty value marks an endpoint. Parent IDs describe the topic hierarchy and do
not change routes. Keep the existing examples and their code-line anchors stable.
The short tutorial links to the authoritative example in `setup`; troubleshooting
uses symptom, check, remedy and success criteria. Translate rich-block fields,
diagram descriptions and graph node/port text as well as ordinary prose.

License texts in `assets/licenses` are byte-exact copies of the project's notices
and the pinned CyDoc/build-dependency licenses; update their source and provenance
together when changing dependencies. They are copied into `DocData/assets/licenses`.

The current generator has a build step that refreshes its own `dist/viewer.css`.
Use the installed package in `internal/build`, not the neighboring CyDoc checkout,
to keep generation writes inside this workspace.

`verify-export.mjs` checks the two locale sets, headings, reading paths, retained
notices, shipped local resources and the separation of the AI sidecar. For an
update, pass `--baseline PATH` with a saved previous manifest to check that its
page, section and code-line destinations still exist. Also exercise the real
reader through `file://`, including search, both languages, narrow layout,
diagram enlargement and graph text/exploration controls. Keep screenshots and
verification reports under `internal/`, outside the human manual.

CyAudioCore is a library and has no application Help/F1 binding. Its README links
to the hosted reader and the local `Documentation/Documentation.html`. A consumer
can open `Documentation.html#/en/setup/first-block` (or `/fr/`) after converting
the installed path to a properly encoded file URL with its platform path API.
The existing CMake rule already installs the complete generated directory.

## GitHub Pages

The hosted reader is <https://mrmybal.github.io/CyAudioCore/>. Its hash routes are
`#/en/overview` and `#/fr/overview`; `Documentation.html` remains an entry point.
The installed, offline `Documentation/` export is unchanged by hosting.

After generating and checking the manual, prepare the static site:

```sh
node .CyDocBuild/build.mjs --check
node .CyDocBuild/export-pages.mjs --to-docs
```

The exporter retains a fresh snapshot under `build/github-pages` and copies the
generated site into `docs/` when `--to-docs` is supplied. Existing developer
Markdown guides are retained; unexpected generated assets or symlinks are refused.
The site contains the complete manual, a byte-identical `index.html` and `.nojekyll`.
Inspect and scan the updated files before committing to `main`. GitHub Pages
publishes `main` from `/docs`; a separate deployment branch is not required.
Do not copy the repository root, authoring workspace or build directory to Pages.
Commit both `Documentation/` and the matching generated files under `docs/` on
`main` after each manual change. No custom workflow or remote build is required.

GitHub runs its managed Pages deployment even for a prebuilt branch source.
See [GitHub's publishing-source documentation](https://docs.github.com/en/pages/getting-started-with-github-pages/configuring-a-publishing-source-for-your-github-pages-site).
The export command performs no Git operations, network access or deployment.
