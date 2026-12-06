# Publish the source on GitHub

Intended public repository: `Itamar-Shalev/axis-face-recognition-acap`.

These instructions also work when starting from the source ZIP. The archive
contains source files and documentation, not an installed application or private
enrollment data.

## First publication from the source ZIP

1. Extract the ZIP and open a terminal in the folder containing `README.md`.
2. Install Git and the official [GitHub CLI](https://cli.github.com/).
3. Sign in interactively and confirm the account:

   ```powershell
   gh auth login
   gh api user --jq .login
   ```

   The account should be `Itamar-Shalev`. Keep credentials in the CLI's sign-in
   flow; do not paste them into source files or commit messages.

4. Initialize the local repository if the extracted folder has no Git history:

   ```powershell
   git init -b main
   git config user.name "Itamar Shalev"
   git config user.email "137436840+Itamar-Shalev@users.noreply.github.com"
   git add .
   git diff --cached --stat
   git commit -m "Add experimental ACAP face recognition lab"
   ```

   Check that the staged files contain only the project source and documentation.
   The supplied ignore rules exclude models, photos, galleries and build output.

5. Create the public repository and push:

   ```powershell
   gh repo create axis-face-recognition-acap --public --source=. --remote=origin --push --description "Native AXIS ACAP face recognition lab for Q1728 / ARTPEC-9 / AXIS OS 13"
   ```

   Run this once. If the repository already exists, inspect it before connecting
   your source; do not overwrite existing work or force-push.

6. Open the repository's **Actions** tab. The automatic checks include an SDK
   target compile. Wait for that job before describing the project as compiled.

## Build a development package

Follow the README's manual **Check and build ACAP** workflow and supply your
camera's Developer Mode `vendorId`. Never supply its OAK or login password.

Only a successful real-vendor package run produces the downloadable `.eap` for
installation. Record the first camera test in `docs/VALIDATION.md` before tagging
a working release or adding claims about measured speed or accuracy.
