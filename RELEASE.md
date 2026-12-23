# Releasing

A release builds the firmware, attaches it to the release and publishes the web installer. Installed bridges
offer it as an update in Home Assistant, so only release what is meant for everyone; mark anything else as a
prerelease. A prerelease that becomes a full release later is published to the installer at that moment.

1. Merge the changes and wait until CI is green on `main`.
2. Pick the version: a patch for fixes, a minor for features, a major when users have to change something.
3. Write the notes for people who own a bike, not for developers:
   - what changed and for which displays, with thanks to whoever reported or tested it;
   - what is confirmed on a real bike and what is not;
   - how to upgrade, and what changes in Home Assistant;
   - a link to the full changelog.
4. Publish:

   ```bash
   gh release create vX.Y.Z --target main --title vX.Y.Z --notes-file notes.md
   ```

5. Check the *Web Installer* workflow, the files on the release and the version in the
   [manifest](https://stein155.github.io/tenways-bridge/manifest.json).
