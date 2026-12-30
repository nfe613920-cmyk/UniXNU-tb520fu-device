// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Controller.h"
#include "Rails.h"

namespace lapis_camera {
class BoardIo final : public Controller {
    Rails rails;
    bool identifyPmic() final;
    bool ldo(unsigned index, bool on) final;
public:
    explicit BoardIo(Platform &hw) : Controller(hw) {}
};
}
