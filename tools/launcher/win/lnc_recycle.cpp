#include "lnc_recycle.h"
#include "lnc_text.h"
#include <shellapi.h>
#include <shobjidl.h>
#include <system_error>

namespace {
	struct com_scope
	{
		HRESULT entered = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

		com_scope() = default;
		com_scope(const com_scope&) = delete;
		com_scope& operator=(const com_scope&) = delete;
		~com_scope()
		{
			if (SUCCEEDED(entered)) CoUninitialize();
		}
	};

	HRESULT recycle_with(IFileOperation& operation, const std::filesystem::path& folder, HWND window)
	{
		const DWORD ask = window ? FOF_WANTNUKEWARNING : FOF_NOCONFIRMMKDIR;
		HRESULT result = operation.SetOperationFlags(FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE | ask);
		if (SUCCEEDED(result) && window) result = operation.SetOwnerWindow(window);
		IShellItem* item = nullptr;
		if (SUCCEEDED(result)) result = SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&item));
		if (FAILED(result)) return result;
		result = operation.DeleteItem(item, nullptr);
		item->Release();
		return SUCCEEDED(result) ? operation.PerformOperations() : result;
	}
}

std::string lnc::recycle(const std::filesystem::path& folder, HWND window)
{
	const com_scope com;
	IFileOperation* operation = nullptr;
	HRESULT result = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&operation));
	if (FAILED(result)) return error_text(static_cast<unsigned long>(result));
	result = recycle_with(*operation, folder, window);
	operation->Release();
	if (FAILED(result)) return error_text(static_cast<unsigned long>(result));

	std::error_code error;
	return std::filesystem::exists(folder, error) ? "it was not moved to the Recycle Bin" : "";
}
