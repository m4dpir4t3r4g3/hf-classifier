// A telegraph by frequency shift (F1B): two tones keyed in turn, one on
// whenever the other is off, at a steady rate: recognised from an emission's
// audio whatever it carries, with its rate, its shift, and whether it idles
// (the two tones in turn, without end) or sends.
//
//   audio -> 3 kHz complex baseband -> spectrum over some seconds: two lines
//        60 to 1000 Hz apart, of like strength, holding most of the power
//     -> the power in each, every third of a millisecond or so, and which of
//        the two is on: hardly ever both or neither (two carriers, Morse, a
//        fading line and a modem's lines fail here)
//     -> the moments it changes: they lie on a grid, whose step is the length
//        of a bit. Rates from 33 to 210 Bd are tried: the slowest one all the
//        moments fit (a telegraph with a stop bit of one and a half fits at
//        twice its rate only; its shortest stretch tells)
//
// On the user's recordings of 2026-12-16: 5443.87 and 5448.37 kHz (200 Hz,
// 50 Bd, idling), 5450.87 (125 Hz, 50 Bd, idling) and 5232.35 kHz (200 Hz)
// had been called a time signal, PSK, or nothing.
#pragma once

#include <cstddef>
#include <memory>
#include <string>

namespace hfc {

struct Telegraph {
  double baud = 0, shiftHz = 0;
  double centreHz = 0;   // the tones' middle, from the audio centre given
  bool idle = false;     // the two tones in turn, bit by bit
  double agree = 0;      // 0..1: how well the changes fit the rate's grid
  bool found() const { return baud > 0; }
  // "F1B 50 Bd, shift 200 Hz".
  std::string text() const;
};

class TelegraphMeter {
 public:
  // Real audio at `rate` (a multiple of 3 kHz), the emission around
  // `audioCentre`, heard `widthHz` wide.
  TelegraphMeter(double rate, double audioCentre, double widthHz);
  ~TelegraphMeter();
  TelegraphMeter(const TelegraphMeter&) = delete;
  TelegraphMeter& operator=(const TelegraphMeter&) = delete;
  void process(const float* audio, std::size_t n);
  // What was found last (found() false: nothing yet, or no longer).
  const Telegraph& now() const;
  // How many seconds in a row it has been the same.
  double sureSeconds() const;
  // How often it has looked so far (now() is new after each).
  int looks() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace hfc
