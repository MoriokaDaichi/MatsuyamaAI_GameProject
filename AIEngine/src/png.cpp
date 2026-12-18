#include "png.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

std::string hrStr(const char* what, HRESULT hr) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "0x%08X", (unsigned)hr);
  return std::string(what) + " failed (HRESULT " + buf + ")";
}

}  // namespace

bool writePngBgra(const std::wstring& path, const uint8_t* bgra, int width, int height, int rowPitch,
                  std::string& err) {
  HRESULT hr = S_OK;

  ComPtr<IWICImagingFactory> factory;
  hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(hr)) { err = hrStr("WIC factory", hr); return false; }

  ComPtr<IWICStream> stream;
  hr = factory->CreateStream(stream.GetAddressOf());
  if (FAILED(hr)) { err = hrStr("WIC CreateStream", hr); return false; }
  hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
  if (FAILED(hr)) { err = hrStr("WIC InitializeFromFilename", hr); return false; }

  ComPtr<IWICBitmapEncoder> encoder;
  hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
  if (FAILED(hr)) { err = hrStr("WIC CreateEncoder(PNG)", hr); return false; }
  hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  if (FAILED(hr)) { err = hrStr("WIC encoder Initialize", hr); return false; }

  ComPtr<IWICBitmapFrameEncode> frame;
  hr = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
  if (FAILED(hr)) { err = hrStr("WIC CreateNewFrame", hr); return false; }
  hr = frame->Initialize(nullptr);
  if (FAILED(hr)) { err = hrStr("WIC frame Initialize", hr); return false; }
  hr = frame->SetSize((UINT)width, (UINT)height);
  if (FAILED(hr)) { err = hrStr("WIC SetSize", hr); return false; }

  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  hr = frame->SetPixelFormat(&fmt);
  if (FAILED(hr)) { err = hrStr("WIC SetPixelFormat", hr); return false; }

  ComPtr<IWICBitmap> bitmap;
  hr = factory->CreateBitmapFromMemory((UINT)width, (UINT)height, GUID_WICPixelFormat32bppBGRA, (UINT)rowPitch,
                                       (UINT)(rowPitch * height), const_cast<BYTE*>(bgra), bitmap.GetAddressOf());
  if (FAILED(hr)) { err = hrStr("WIC CreateBitmapFromMemory", hr); return false; }
  hr = frame->WriteSource(bitmap.Get(), nullptr);
  if (FAILED(hr)) { err = hrStr("WIC WriteSource", hr); return false; }

  hr = frame->Commit();
  if (FAILED(hr)) { err = hrStr("WIC frame Commit", hr); return false; }
  hr = encoder->Commit();
  if (FAILED(hr)) { err = hrStr("WIC encoder Commit", hr); return false; }
  return true;
}

bool readPngBgra(const std::string& pathUtf8, std::vector<uint8_t>& outPixels, int& outW, int& outH, std::string& err) {
  const int wn = MultiByteToWideChar(CP_UTF8, 0, pathUtf8.data(), static_cast<int>(pathUtf8.size()), nullptr, 0);
  std::wstring wpath(static_cast<size_t>(wn), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, pathUtf8.data(), static_cast<int>(pathUtf8.size()), wpath.data(), wn);

  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(hr)) {
    err = hrStr("WIC factory", hr);
    return false;
  }
  ComPtr<IWICBitmapDecoder> decoder;
  hr = factory->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
                                          decoder.GetAddressOf());
  if (FAILED(hr)) {
    err = "cannot open image: " + pathUtf8;
    return false;
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, frame.GetAddressOf());
  if (FAILED(hr)) {
    err = hrStr("WIC GetFrame", hr);
    return false;
  }
  UINT w = 0;
  UINT h = 0;
  frame->GetSize(&w, &h);
  if (w == 0 || h == 0 || w > 8192 || h > 8192) {
    err = "unsupported image size";
    return false;
  }
  ComPtr<IWICFormatConverter> conv;
  hr = factory->CreateFormatConverter(conv.GetAddressOf());
  if (FAILED(hr)) {
    err = hrStr("WIC CreateFormatConverter", hr);
    return false;
  }
  hr = conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                        WICBitmapPaletteTypeCustom);
  if (FAILED(hr)) {
    err = hrStr("WIC converter Initialize", hr);
    return false;
  }
  const UINT stride = w * 4u;
  outPixels.resize(static_cast<size_t>(stride) * static_cast<size_t>(h));
  hr = conv->CopyPixels(nullptr, stride, static_cast<UINT>(outPixels.size()), outPixels.data());
  if (FAILED(hr)) {
    err = hrStr("WIC CopyPixels", hr);
    return false;
  }
  outW = static_cast<int>(w);
  outH = static_cast<int>(h);
  return true;
}
