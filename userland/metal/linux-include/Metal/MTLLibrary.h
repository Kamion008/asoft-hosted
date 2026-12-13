// MTLLibrary.h for the iOS 27 Metal API over an older iPhoneOS SDK.
//
// MTLLanguageVersion's values are (major << 16) + minor; the 16.5 SDK stops at 3_0, and the
// plug-in asks for 3_1 (iOS 17). Added as the same enum's next value, not a new type.
#include_next <Metal/MTLLibrary.h>
enum {
    MTLLanguageVersion3_1 = (3 << 16) + 1,
};
