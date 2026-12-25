# Release validation

Run `tools/release/validate-v004.sh /absolute/path/TONE3000-0.0.4.pkg [source-sha]` before signing or publication. It fails closed when the installer cannot be expanded, any Standalone, AUv2, VST3, CLAP, or AAX payload is absent, AppleDouble files or forbidden SDK development markers are present, provenance is missing, or available macOS signature, stapler, or Gatekeeper checks fail. The script only inspects the package and makes no publication changes.
