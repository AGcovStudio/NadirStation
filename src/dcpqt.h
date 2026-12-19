#pragma once
#include "dcp.h"
#include <QMetaType>

using DcpUpdatePtr = std::shared_ptr<const nadirstation::dcp::Update>;
Q_DECLARE_METATYPE(DcpUpdatePtr)
