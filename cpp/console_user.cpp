#include "util/console_user.h"

#include <nn/act/client_cpp.h>
#include <nn/result.h>

extern "C" uint32_t
cobalt_console_user_id(void)
{
   if (NNResult_IsFailure(nn::act::Initialize())) {
      return 0;
   }
   /* The persistent ID, not the slot: a slot is reused when a user is deleted
    * and another made, and their files must not be picked up by the next. */
   const uint32_t id = nn::act::GetPersistentId();
   nn::act::Finalize();
   return id;
}
