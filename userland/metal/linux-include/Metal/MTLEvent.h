// MTLEvent.h for the iOS 27 Metal API over an older iPhoneOS SDK.
//
// The 16.5 SDK's MTLSharedEvent has no blocking wait; the plug-in's checks call
// `- waitUntilSignaledValue:timeoutMS:` (the frontend implements exactly this signature over
// nmb_shared_event_wait). A protocol cannot be extended after its definition (clang ignores a
// duplicate definition), so the declaration is injected into the protocol's property line:
// the macro below expands inside the SDK header, and is undefined again right after it.
#define signaledValue signaledValue; \
    - (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)milliseconds
#include_next <Metal/MTLEvent.h>
#undef signaledValue
