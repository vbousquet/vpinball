// license:GPLv3+

#pragma once

// Ambient occlusion mode encoded in the two legacy boolean settings. The (true,true)
// combination previously collapsed to Disabled through boolean precedence and is intentionally
// reused for baked AO to avoid a settings migration.
enum class AOMode : int
{
   Disabled = 0,
   Static = 1,
   Dynamic = 2,
   Baked = 3,
};

inline AOMode DecodeAOMode(const bool disableAO, const bool dynamicAO)
{
   if (disableAO)
      return dynamicAO ? AOMode::Baked : AOMode::Disabled;
   return dynamicAO ? AOMode::Dynamic : AOMode::Static;
}

inline void EncodeAOMode(const AOMode mode, bool &disableAO, bool &dynamicAO)
{
   switch (mode)
   {
   case AOMode::Disabled:
      disableAO = true;
      dynamicAO = false;
      break;
   case AOMode::Dynamic:
      disableAO = false;
      dynamicAO = true;
      break;
   case AOMode::Baked:
      disableAO = true;
      dynamicAO = true;
      break;
   case AOMode::Static:
   default:
      disableAO = false;
      dynamicAO = false;
      break;
   }
}
