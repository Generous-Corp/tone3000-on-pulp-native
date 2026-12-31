HOLD

- `native/src/CatalogSignIn.hpp:79` labels a session with only a retained refresh token as `Sign Out` after network refresh failure. Require a non-empty access token before showing `Sign Out`, and add coverage in `native/tools/test-catalog-session.cpp:240` for this label edge case.