#pragma once

#include "ewaib.h"
#include <QMetaType>

using EwaibUpdatePtr = std::shared_ptr<const nadirstation::ewaib::Update>;
Q_DECLARE_METATYPE(EwaibUpdatePtr)
