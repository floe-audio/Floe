// Copyright (c) 2017 HiFi-LoFi
//
// SPDX-License-Identifier: MIT

#include "AudioFFT.h"

#include <cassert>
#include <cmath>
#include <cstring>


#if defined(AUDIOFFT_APPLE_ACCELERATE)
  #define AUDIOFFT_APPLE_ACCELERATE_USED
  #include <Accelerate/Accelerate.h>
  #include <vector>
#elif defined (AUDIOFFT_PFFFT)
  #define AUDIOFFT_PFFFT_USED
  #include <pffft.h>
#else
  #error "Define AUDIOFFT_APPLE_ACCELERATE or AUDIOFFT_PFFFT"
#endif


namespace audiofft
{

  namespace detail
  {

    class AudioFFTImpl
    {
    public:
      AudioFFTImpl() = default;
      AudioFFTImpl(const AudioFFTImpl&) = delete;
      AudioFFTImpl& operator=(const AudioFFTImpl&) = delete;
      virtual ~AudioFFTImpl() = default;
      virtual void init(size_t size) = 0;
      virtual void fft(const float* data, float* re, float* im) = 0;
      virtual void ifft(float* data, const float* re, const float* im) = 0;
    };


    constexpr bool IsPowerOf2(size_t val)
    {
      return (val == 1 || (val & (val-1)) == 0);
    }


    template<typename TypeDest, typename TypeSrc>
    void ConvertBuffer(TypeDest* dest, const TypeSrc* src, size_t len)
    {
      for (size_t i=0; i<len; ++i)
      {
        dest[i] = static_cast<TypeDest>(src[i]);
      }
    }


    template<typename TypeDest, typename TypeSrc, typename TypeFactor>
    void ScaleBuffer(TypeDest* dest, const TypeSrc* src, const TypeFactor factor, size_t len)
    {
      for (size_t i=0; i<len; ++i)
      {
        dest[i] = static_cast<TypeDest>(static_cast<TypeFactor>(src[i]) * factor);
      }
    }

  } // End of namespace detail


  // ================================================================


#ifdef AUDIOFFT_APPLE_ACCELERATE_USED


  /**
   * @internal
   * @class AppleAccelerateFFT
   * @brief FFT implementation using the Apple Accelerate framework internally
   */
  class AppleAccelerateFFT : public detail::AudioFFTImpl
  {
  public:
    AppleAccelerateFFT() :
      detail::AudioFFTImpl(),
      _size(0),
      _powerOf2(0),
      _fftSetup(0),
      _re(),
      _im()
    {
    }

    AppleAccelerateFFT(const AppleAccelerateFFT&) = delete;
    AppleAccelerateFFT& operator=(const AppleAccelerateFFT&) = delete;

    virtual ~AppleAccelerateFFT()
    {
      init(0);
    }

    virtual void init(size_t size) override
    {
      if (_fftSetup)
      {
        vDSP_destroy_fftsetup(_fftSetup);
        _size = 0;
        _powerOf2 = 0;
        _fftSetup = 0;
        _re.clear();
        _im.clear();
      }

      if (size > 0)
      {
        _size = size;
        _powerOf2 = 0;
        while ((1 << _powerOf2) < _size)
        {
          ++_powerOf2;
        }
        _fftSetup = vDSP_create_fftsetup(_powerOf2, FFT_RADIX2);
        _re.resize(_size / 2);
        _im.resize(_size / 2);
      }
    }

    virtual void fft(const float* data, float* re, float* im) override
    {
      const size_t size2 = _size / 2;
      DSPSplitComplex splitComplex;
      splitComplex.realp = re;
      splitComplex.imagp = im;
      vDSP_ctoz(reinterpret_cast<const COMPLEX*>(data), 2, &splitComplex, 1, size2);
      vDSP_fft_zrip(_fftSetup, &splitComplex, 1, _powerOf2, FFT_FORWARD);
      const float factor = 0.5f;
      vDSP_vsmul(re, 1, &factor, re, 1, size2);
      vDSP_vsmul(im, 1, &factor, im, 1, size2);
      re[size2] = im[0];
      im[0] = 0.0f;
      im[size2] = 0.0f;
    }

    virtual void ifft(float* data, const float* re, const float* im) override
    {
      const size_t size2 = _size / 2;
      ::memcpy(_re.data(), re, size2 * sizeof(float));
      ::memcpy(_im.data(), im, size2 * sizeof(float));
      _im[0] = re[size2];
      DSPSplitComplex splitComplex;
      splitComplex.realp = _re.data();
      splitComplex.imagp = _im.data();
      vDSP_fft_zrip(_fftSetup, &splitComplex, 1, _powerOf2, FFT_INVERSE);
      vDSP_ztoc(&splitComplex, 1, reinterpret_cast<COMPLEX*>(data), 2, size2);
      const float factor = 1.0f / static_cast<float>(_size);
      vDSP_vsmul(data, 1, &factor, data, 1, _size);
    }

  private:
    size_t _size;
    size_t _powerOf2;
    FFTSetup _fftSetup;
    std::vector<float> _re;
    std::vector<float> _im;
  };


  /**
   * @internal
   * @brief Concrete FFT implementation
   */
  typedef AppleAccelerateFFT AudioFFTImplementation;


#endif // AUDIOFFT_APPLE_ACCELERATE_USED

    // ================================================================
    
    
#ifdef AUDIOFFT_PFFFT_USED
    
class PFFFTFFT : public detail::AudioFFTImpl
{
public:
    PFFFTFFT() : detail::AudioFFTImpl() {}
    
    PFFFTFFT(const PFFFTFFT&) = delete;
    PFFFTFFT& operator=(const PFFFTFFT&) = delete;
    
    virtual ~PFFFTFFT() {
        if (setup) pffft_destroy_setup(setup);
        if (cmplx) pffft_aligned_free(cmplx);
    }
    
    void init(size_t size) override {
        assert((size & (size - 1)) == 0); // power of two check
        if (setup) {
            pffft_destroy_setup(setup);
            setup = nullptr;
        }
        if (cmplx) {
            pffft_aligned_free(cmplx);
            cmplx = nullptr;
        }
        if (n != size) {
            n = (int)size;
            if (n > 0) {
                setup = pffft_new_setup((int)n, PFFFT_REAL);
                cmplx = (float*)pffft_aligned_malloc(n*sizeof(float));
            }
        }
    }
    
    void fft(const float* data, float* re, float* im) override {
        pffft_transform_ordered(setup, data, cmplx, nullptr, PFFFT_FORWARD);
        int n2 = n>>1;
        int j = 1;
        for (int i = 2; i < n; i += 2) {
            re[j] = cmplx[i];
            im[j] = cmplx[i + 1];
            j++;
        }
        re[0] = cmplx[0]; im[0] = 0.f;
        re[n2] = cmplx[1]; im[n2] = 0.f;
   }
    
    void ifft(float* data, const float* re, const float* im) override {
        int n2 = n>>1;
        int j = 1;
        for (int i = 2; i < n; i += 2) {
            cmplx[i] = re[j];
            cmplx[i + 1] = im[j];
            j++;
        }
        cmplx[0] = re[0]; // dc magnitude
        cmplx[1] = re[n2]; // nyquist magnitude
        
        pffft_transform_ordered(setup, cmplx, data, nullptr, PFFFT_BACKWARD);
        detail::ScaleBuffer(data, data, 1.0f/float(n), (size_t)n);
    }
    
private:
    PFFFT_Setup* setup = nullptr;
    float* cmplx = nullptr; // interleaved complex buffer
    int n = 0;
};

typedef PFFFTFFT AudioFFTImplementation;

#endif // AUDIOFFT_PFFFT_USED


  // =============================================================


  AudioFFT::AudioFFT() :
    _impl(new AudioFFTImplementation())
  {
  }


  AudioFFT::~AudioFFT()
  {
  }


  void AudioFFT::init(size_t size)
  {
    assert(detail::IsPowerOf2(size));
    _impl->init(size);
  }


  void AudioFFT::fft(const float* data, float* re, float* im)
  {
    _impl->fft(data, re, im);
  }


  void AudioFFT::ifft(float* data, const float* re, const float* im)
  {
    _impl->ifft(data, re, im);
  }


  size_t AudioFFT::ComplexSize(size_t size)
  {
    return (size / 2) + 1;
  }

} // End of namespace
