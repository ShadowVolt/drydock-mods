// SPDX-License-Identifier: MIT
// For what is only outlined: it refuses by its name.
#pragma once

#include <stdexcept>
#include <string>

#define NOT_WRITTEN(name) throw std::logic_error(std::string("not written: ") + (name))
