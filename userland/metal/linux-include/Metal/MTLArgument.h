// MTLArgument.h for the iOS 27 Metal API over an older iPhoneOS SDK.
//
// iOS 27's Metal names the binding access enum MTLBindingAccess:
//
//   typedef NS_ENUM(NSUInteger, MTLBindingAccess) {
//       MTLBindingAccessReadOnly = 0, MTLBindingAccessReadWrite = 1, MTLBindingAccessWriteOnly = 2,
//   };
//
// MTLArgumentAccess is its deprecated spelling (the same values it always had; metal2vulkan's
// generated bindings record MTLArgumentAccess* as aliases of MTLBindingAccess*). The 16.5 SDK
// this target's headers come from predates the rename: its `access` properties are declared
// MTLArgumentAccess, so a subclass overriding them with MTLBindingAccess is a type conflict
// ("conflicting return type in implementation of 'access'"). Including the SDK header with the
// old spelling renamed gives the same declarations the iOS 27 SDK has, without restating them.
#define MTLArgumentAccess MTLBindingAccess
#define MTLArgumentAccessReadOnly MTLBindingAccessReadOnly
#define MTLArgumentAccessReadWrite MTLBindingAccessReadWrite
#define MTLArgumentAccessWriteOnly MTLBindingAccessWriteOnly
#include_next <Metal/MTLArgument.h>
