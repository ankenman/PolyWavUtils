// Objective-C bridging header for the Xcode app target.
// Makes the C engine API (wavcore_combine / wavcore_ltc_to_metadata /
// wavcore_split and their structs) visible to Swift without a separate module.
//
// Set this file as "Objective-C Bridging Header" (SWIFT_OBJC_BRIDGING_HEADER)
// in the app target's Build Settings, and make sure the folder containing
// wavcore_c.h is on Header Search Paths.

#import "wavcore_c.h"
