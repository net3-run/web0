// Copyright 2026 The web0 Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef WEB0_PLUGIN_TEST_POLICY_H_
#define WEB0_PLUGIN_TEST_POLICY_H_

// The policy and the config of the V8 host test (0310). Of the two shapes
// the card allows, this one links stand-in definitions of the client answers
// `plugin_context.cc` calls (`IsModuleAllowed`, `IsTrustedOrigin`, `GetConfig`,
// `ClientName`, `AppDir`, `ExeDir`, `ClientVersion`): the file above keeps
// calling them, the client keeps linking its own, and this test target links
// these instead, so `plugin_context.cc` stays one compilation for both. The
// capability vocabulary is no stand-in: it is the one table of
// `web0/plugin/cap.h`, and the test links the Rust crate behind it. The
// policy hook of the other shape was refused: it needs the startup wiring in
// `embed/client/`, which this card may not touch, and it would re-write every
// call site of the context for it.
//
// The answers: the origin of the test, `app://localhost`, may import any
// loaded plugin and is the one trusted origin; there is no UI thread and no
// snapshot of a grant behind it; and the client answers stand-ins of the
// strings a page of the client reads.

#endif  // WEB0_PLUGIN_TEST_POLICY_H_
