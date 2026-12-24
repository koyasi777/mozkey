// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#ifndef MOZC_CONVERTER_IMMUTABLE_CONVERTER_INTERFACE_H_
#define MOZC_CONVERTER_IMMUTABLE_CONVERTER_INTERFACE_H_

#include "converter/segments.h"
#include "request/options.h"

namespace mozc {

class Lattice;
namespace dictionary {
struct LexiconSources;
}  // namespace dictionary

// Perform one-shot conversion with constraints.
// Constraints are encoded in |segments|
class ImmutableConverterInterface {
 public:
  virtual ~ImmutableConverterInterface() = default;

  [[nodiscard]] virtual bool Convert(const ConversionOptions& options,
                                     Segments* segments) const = 0;

  // Synchronous foreground only. Unsupported converters decline before
  // touching the draft, leaving the caller's normal path intact.
  [[nodiscard]] virtual bool ConvertWithLexicon(
      const ConversionOptions&, Segments*,
      const dictionary::LexiconSources&, Lattice* retained = nullptr) const {
    return false;
  }

  // Optional access to a request-owned graph. Never reuse a shared or
  // thread-local lattice after Convert returns.
  [[nodiscard]] virtual bool Convert(const ConversionOptions& options,
                                     Segments* segments, Lattice* lattice) const {
    return false;
  }
  [[nodiscard]] virtual bool RestoreWithBoundaries(
      const ConversionOptions& options, Lattice& lattice, Segments& fixed) const {
    return false;
  }

 protected:
  ImmutableConverterInterface() = default;
};

}  // namespace mozc

#endif  // MOZC_CONVERTER_IMMUTABLE_CONVERTER_INTERFACE_H_
