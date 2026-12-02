// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Moved into the plugin SDK: a receiver plugin declares the same signals.
// Qt meta-types for the IQ blocks and spectra the receivers pass across threads. In one header so
// every file that declares such a signal sees them before moc instantiates the type -- a receiver
// whose moc file sorts before nadirstationdecoder's otherwise breaks the build.
#include <QMetaType>
#include <complex>
#include <memory>
#include <vector>

Q_DECLARE_METATYPE(std::shared_ptr<std::vector<std::complex<float>>>)
Q_DECLARE_METATYPE(std::vector<float>)
