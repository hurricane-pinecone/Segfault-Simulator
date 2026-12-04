#pragma once
#include <sfs/sfs.h>
#include "TemplateEnum.h"
#include "TemplateValueStruct.h"

#include <vector>

// Holds the value types the templates declare, so they're reflected and
// registered: a value struct and an enum are only when a field holds them.
struct [[sfs::component]] TemplateHolder
{
  TemplateEnum choice = TemplateEnum::First;
  TemplateValueStruct value;
  std::vector<TemplateValueStruct> values;
};
