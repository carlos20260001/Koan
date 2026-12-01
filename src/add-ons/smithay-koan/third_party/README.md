# Third-party sources

## smithay

Smithay, https://github.com/Smithay/smithay, MIT (`smithay/LICENSE.txt`).

- Commit: `840be4e6db402d2c3d92e624955e805a68604454` (master, 2026-11-29,
  version 0.7.0).
- The library as is: `git archive` of that commit without the example
  compositors and helper crates (`anvil/`, `smallvil/`, `wlcs_anvil/`,
  `smithay-drm-extras/`, `test_clients/`) and `.github/`. Nothing else is
  changed; patches, if ever needed, go in separate commits that say so.
- Update: archive the new commit the same way, replace the directory,
  `cargo update -p smithay`, re-vendor (`../vendor`), run the tests.
