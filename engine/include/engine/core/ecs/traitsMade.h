#pragma once

// Whether sfs-codegen made the traits that tell marked types apart (scene
// data: sceneData.h; relationships: relationTraits.h). A build without it
// (engine-core alone) has none, so it can't check the marking, and every type
// has the unmarked traits.

namespace sfs::detail
{

#if __has_include("engine/generated/engineEventTraits.gen.h")
/** Whether this build's types have codegen-made traits. */
inline constexpr bool TRAITS_MADE = true;
#else
/** Whether this build's types have codegen-made traits. */
inline constexpr bool TRAITS_MADE = false;
#endif

} // namespace sfs::detail
