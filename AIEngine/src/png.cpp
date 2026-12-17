#include "png.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>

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
