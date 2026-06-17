// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.
#include "pch.hpp"
#include <dxc\Dxcapi.h>
#include <DxbcConverter.h>
#include <dxc\DxilContainer\dxilpipelinestatevalidation.h>
#include <limits>
#include <vector>

#include "../../DirectXShaderCompiler/projects/dxilconv/include/ScorpiDxbcToDxil.h"
#include "../../../umd/scorpi_umd_log.h"

namespace D3D11On12
{
    static SIZE_T ScorpiShaderByteSize(_In_opt_ const UINT* pShaderCode)
    {
        if (pShaderCode == nullptr)
        {
            return 0;
        }

        constexpr UINT dxbcSignature = 'CBXD';
        if (pShaderCode[0] == dxbcSignature)
        {
            return pShaderCode[6];
        }
        return static_cast<SIZE_T>(pShaderCode[1]) * sizeof(UINT);
    }

    static void AppendSignatureEntries(
        std::vector<BYTE>& signatureDump,
        uint32_t& offset,
        const D3D11_1DDIARG_SIGNATURE_ENTRY2* pSignature,
        UINT count)
    {
        if (count == 0)
        {
            offset = 0;
            return;
        }
        if (pSignature == nullptr)
        {
            ThrowFailure(E_INVALIDARG);
        }

        offset = static_cast<UINT>(signatureDump.size());
        const SIZE_T oldSize = signatureDump.size();
        const SIZE_T byteCount = static_cast<SIZE_T>(count) * sizeof(ScorpiShaderSignatureEntry);
        if (byteCount > std::numeric_limits<SIZE_T>::max() - oldSize)
        {
            throw std::bad_alloc();
        }
        signatureDump.resize(oldSize + byteCount);
        auto* pDest = reinterpret_cast<ScorpiShaderSignatureEntry*>(signatureDump.data() + oldSize);
        for (UINT i = 0; i < count; ++i)
        {
            pDest[i] = {};
            pDest[i].system_value = static_cast<uint32_t>(pSignature[i].SystemValue);
            pDest[i].register_index = pSignature[i].Register;
            pDest[i].mask = pSignature[i].Mask;
            pDest[i].stream = pSignature[i].Stream;
            pDest[i].component_type = static_cast<uint32_t>(pSignature[i].RegisterComponentType);
            pDest[i].min_precision = static_cast<uint32_t>(pSignature[i].MinPrecision);
        }
    }

    static std::vector<BYTE> BuildScorpiSignatureDump(
        const D3D11_1DDIARG_SIGNATURE_ENTRY2* pInputSignature,
        UINT NumInputSignatureElements,
        const D3D11_1DDIARG_SIGNATURE_ENTRY2* pOutputSignature,
        UINT NumOutputSignatureElements,
        const D3D11_1DDIARG_SIGNATURE_ENTRY2* pPatchConstantSignature,
        UINT NumPatchConstantSignatureElements)
    {
        ScorpiShaderSignatureMetadata metadata = {};
        metadata.version = SCORPI_SHADER_SIGNATURE_METADATA_VERSION;
        metadata.signature_entry_size = sizeof(ScorpiShaderSignatureEntry);
        metadata.input_count = NumInputSignatureElements;
        metadata.output_count = NumOutputSignatureElements;
        metadata.patch_count = NumPatchConstantSignatureElements;

        std::vector<BYTE> signatureDump(sizeof(metadata));
        AppendSignatureEntries(signatureDump, metadata.input_offset, pInputSignature, NumInputSignatureElements);
        AppendSignatureEntries(signatureDump, metadata.output_offset, pOutputSignature, NumOutputSignatureElements);
        AppendSignatureEntries(signatureDump, metadata.patch_offset, pPatchConstantSignature, NumPatchConstantSignatureElements);
        memcpy(signatureDump.data(), &metadata, sizeof(metadata));
        return signatureDump;
    }

    static UINT SemanticNameCharSum(const char* name)
    {
        UINT sum = 0;
        if (name == nullptr)
        {
            return sum;
        }
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name);
             *p != '\0';
             ++p)
        {
            sum += static_cast<UINT>(tolower(*p));
        }
        return sum;
    }

    static const char* SystemValueSemanticName(D3D10_SB_NAME systemValue)
    {
        switch (systemValue)
        {
        case D3D10_SB_NAME_POSITION:
            return "SV_Position";
        case D3D10_SB_NAME_CLIP_DISTANCE:
            return "SV_ClipDistance";
        case D3D10_SB_NAME_CULL_DISTANCE:
            return "SV_CullDistance";
        case D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX:
            return "SV_RenderTargetArrayIndex";
        case D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX:
            return "SV_ViewportArrayIndex";
        case D3D10_SB_NAME_VERTEX_ID:
            return "SV_VertexID";
        case D3D10_SB_NAME_PRIMITIVE_ID:
            return "SV_PrimitiveID";
        case D3D10_SB_NAME_INSTANCE_ID:
            return "SV_InstanceID";
        case D3D10_SB_NAME_IS_FRONT_FACE:
            return "SV_IsFrontFace";
        case D3D10_SB_NAME_SAMPLE_INDEX:
            return "SV_SampleIndex";
        default:
            return "SV_Unknown";
        }
    }

    static std::string SyntheticArbitrarySemanticName(UINT)
    {
        return "SCORPI";
    }

    static void PopulateSignatureParserFromDDI(
        CSignatureParser& parser,
        const D3D11_1DDIARG_SIGNATURE_ENTRY2* pSignature,
        UINT count,
        std::vector<D3D11_SIGNATURE_PARAMETER>& parameters,
        std::vector<UINT>& charSums,
        std::vector<std::string>& semanticNames) noexcept(false)
    {
        parameters.clear();
        charSums.clear();
        semanticNames.clear();
        if (pSignature == nullptr || count == 0)
        {
            ThrowFailure(parser.ReadSignature11_1(nullptr, nullptr, 0));
            return;
        }

        for (UINT i = 0; i < count; ++i)
        {
            const D3D11_1DDIARG_SIGNATURE_ENTRY2& source = pSignature[i];
            if (source.Mask == 0 ||
                (source.SystemValue == D3D10_SB_NAME_UNDEFINED &&
                 source.Register == UINT_MAX) ||
                (source.SystemValue == D3D10_SB_NAME_UNDEFINED &&
                 source.RegisterComponentType == D3D10_SB_REGISTER_COMPONENT_UNKNOWN))
            {
                continue;
            }

            D3D11_SIGNATURE_PARAMETER dest = {};
            dest.Stream = source.Stream;
            dest.SemanticIndex = 0;
            dest.SystemValue = static_cast<D3D10_SB_NAME>(source.SystemValue);
            dest.ComponentType =
                static_cast<D3D10_SB_REGISTER_COMPONENT_TYPE>(source.RegisterComponentType);
            dest.Register = source.Register;
            dest.Mask = source.Mask;
            dest.AlwaysReads_Mask = 0;
            dest.MinPrecision = static_cast<D3D_MIN_PRECISION>(source.MinPrecision);

            if (dest.SystemValue == D3D10_SB_NAME_UNDEFINED)
            {
                dest.SemanticIndex = source.Register;
                semanticNames.emplace_back(SyntheticArbitrarySemanticName(source.Register));
            }
            else
            {
                semanticNames.emplace_back(SystemValueSemanticName(dest.SystemValue));
            }

            parameters.emplace_back(dest);
        }

        charSums.resize(parameters.size());
        for (UINT i = 0; i < parameters.size(); ++i)
        {
            parameters[i].SemanticName = const_cast<char*>(semanticNames[i].c_str());
            charSums[i] = SemanticNameCharSum(parameters[i].SemanticName);
        }

        HRESULT hr = parser.ReadSignature11_1(
            parameters.empty() ? nullptr : parameters.data(),
            charSums.empty() ? nullptr : charSums.data(),
            static_cast<UINT>(parameters.size()));
        ThrowFailure(hr);
    }

    static HRESULT ScorpiDxbcToDxilStatusToHResult(int status)
    {
        switch (status)
        {
        case SCORPI_DXBC_TO_DXIL_OK:
            return S_OK;
        case SCORPI_DXBC_TO_DXIL_INVALID_ARGUMENT:
            return E_INVALIDARG;
        case SCORPI_DXBC_TO_DXIL_INVALID_SHADER:
        case SCORPI_DXBC_TO_DXIL_INVALID_SIGNATURES:
        case SCORPI_DXBC_TO_DXIL_CONVERSION_FAILED:
        case SCORPI_DXBC_TO_DXIL_INTERNAL_ERROR:
        default:
            return E_FAIL;
        }
    }

    void PopulateShaderSemanticsFromDDI(
        SShaderSemantics& semantics,
        const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSignatures) noexcept(false)
    {
        if (pSignatures == nullptr)
        {
            return;
        }

        PopulateSignatureParserFromDDI(
            semantics.m_InputSignature,
            pSignatures->pInputSignature,
            pSignatures->NumInputSignatureEntries,
            semantics.m_InputParameters,
            semantics.m_InputSemanticNameCharSums,
            semantics.m_InputSemanticNames);
        PopulateSignatureParserFromDDI(
            semantics.m_OutputSignature,
            pSignatures->pOutputSignature,
            pSignatures->NumOutputSignatureEntries,
            semantics.m_OutputParameters,
            semantics.m_OutputSemanticNameCharSums,
            semantics.m_OutputSemanticNames);
    }

    void PopulateShaderSemanticsFromDDI(
        SShaderSemantics& semantics,
        const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES* pSignatures) noexcept(false)
    {
        if (pSignatures == nullptr)
        {
            return;
        }

        PopulateSignatureParserFromDDI(
            semantics.m_InputSignature,
            pSignatures->pInputSignature,
            pSignatures->NumInputSignatureEntries,
            semantics.m_InputParameters,
            semantics.m_InputSemanticNameCharSums,
            semantics.m_InputSemanticNames);
        PopulateSignatureParserFromDDI(
            semantics.m_OutputSignature,
            pSignatures->pOutputSignature,
            pSignatures->NumOutputSignatureEntries,
            semantics.m_OutputParameters,
            semantics.m_OutputSemanticNameCharSums,
            semantics.m_OutputSemanticNames);
    }

    extern decltype(&DxcCreateInstance) pfnDxcCreateInstance;
    struct DxilConvLoader
    {
        static DxilConvLoader s_this;
        std::mutex m_lock;
        bool m_bTriedLoad = false;
        HMODULE m_hDxilConv = nullptr;
        static HRESULT __stdcall DxcCreateInstance(REFCLSID rclsid, REFIID riid, void** ppv)
        {
            {
                std::lock_guard lock(s_this.m_lock);
                if (s_this.m_bTriedLoad)
                {
                    if (pfnDxcCreateInstance == &DxcCreateInstance)
                    {
                        return E_NOTIMPL;
                    }
                }
                else
                {
                    s_this.m_bTriedLoad = true;
                    s_this.m_hDxilConv = LoadLibraryW(L"dxilconv.dll");
                    if (!s_this.m_hDxilConv)
                    {
                        return HRESULT_FROM_WIN32(GetLastError());
                    }
                    pfnDxcCreateInstance = reinterpret_cast<decltype(&::DxcCreateInstance)>(GetProcAddress(s_this.m_hDxilConv, "DxcCreateInstance"));
                    if (!pfnDxcCreateInstance)
                    {
                        pfnDxcCreateInstance = &DxcCreateInstance;
                        return HRESULT_FROM_WIN32(GetLastError());
                    }
                }
            }
            return pfnDxcCreateInstance(rclsid, riid, ppv);
        }
        ~DxilConvLoader()
        {
            if (m_hDxilConv)
            {
                FreeLibrary(m_hDxilConv);
                m_hDxilConv = nullptr;
            }
        }
    };
    DxilConvLoader DxilConvLoader::s_this;
    decltype(&DxcCreateInstance) pfnDxcCreateInstance = &DxilConvLoader::DxcCreateInstance;

    struct ScorpiDxbcToDxilLoader
    {
        static ScorpiDxbcToDxilLoader s_this;
        std::mutex m_lock;
        bool m_bTriedLoad = false;
        HMODULE m_hModule = nullptr;
        decltype(&ScorpiCreateDxilBinary) m_pfnCreateDxilBinary = nullptr;
        decltype(&ScorpiFreeDxilBinary) m_pfnFreeDxilBinary = nullptr;

        static HRESULT BuildModuleRelativePath(
            _Out_writes_(pathCount) WCHAR* path,
            UINT pathCount)
        {
            if (path == nullptr || pathCount == 0)
            {
                return E_INVALIDARG;
            }

            MEMORY_BASIC_INFORMATION moduleInfo = {};
            if (VirtualQuery(
                    reinterpret_cast<const void*>(&BuildModuleRelativePath),
                    &moduleInfo,
                    sizeof(moduleInfo)) == 0 ||
                moduleInfo.AllocationBase == nullptr)
            {
                return HRESULT_FROM_WIN32(GetLastError());
            }

            const DWORD length = GetModuleFileNameW(
                reinterpret_cast<HMODULE>(moduleInfo.AllocationBase),
                path,
                pathCount);
            if (length == 0)
            {
                return HRESULT_FROM_WIN32(GetLastError());
            }
            if (length >= pathCount)
            {
                return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
            }

            WCHAR* slash = wcsrchr(path, L'\\');
            if (slash == nullptr)
            {
                return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
            }

            slash[1] = L'\0';
            if (wcscat_s(path, pathCount, L"ScorpiDxbcToDxil.dll") != 0)
            {
                return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
            }

            return S_OK;
        }

        HRESULT EnsureLoaded()
        {
            std::lock_guard lock(m_lock);
            if (m_bTriedLoad)
            {
                return (m_pfnCreateDxilBinary && m_pfnFreeDxilBinary) ?
                    S_OK : HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
            }

            m_bTriedLoad = true;
            WCHAR modulePath[MAX_PATH] = {};
            HRESULT hr = BuildModuleRelativePath(modulePath, ARRAYSIZE(modulePath));
            if (SUCCEEDED(hr))
            {
                m_hModule = LoadLibraryExW(
                    modulePath,
                    nullptr,
                    LOAD_WITH_ALTERED_SEARCH_PATH);
                if (!m_hModule)
                {
                    const DWORD error = GetLastError();
                    Warn(
                        "D3D11On12 ScorpiDxbcToDxil load failed: "
                        "path=%ls error=%lu\n",
                        modulePath,
                        error);
                    return HRESULT_FROM_WIN32(error);
                }
            }
            else
            {
                Warn(
                    "D3D11On12 ScorpiDxbcToDxil path resolution failed: "
                    "hr=0x%08x\n",
                    hr);
                m_hModule = LoadLibraryW(L"ScorpiDxbcToDxil.dll");
            }
            if (!m_hModule)
            {
                const DWORD error = GetLastError();
                Warn(
                    "D3D11On12 ScorpiDxbcToDxil load failed: "
                    "name-only error=%lu\n",
                    error);
                return HRESULT_FROM_WIN32(error);
            }

            m_pfnCreateDxilBinary = reinterpret_cast<decltype(m_pfnCreateDxilBinary)>(
                GetProcAddress(m_hModule, "ScorpiCreateDxilBinary"));
            m_pfnFreeDxilBinary = reinterpret_cast<decltype(m_pfnFreeDxilBinary)>(
                GetProcAddress(m_hModule, "ScorpiFreeDxilBinary"));
            if (!m_pfnCreateDxilBinary || !m_pfnFreeDxilBinary)
            {
                const DWORD error = GetLastError();
                FreeLibrary(m_hModule);
                m_hModule = nullptr;
                m_pfnCreateDxilBinary = nullptr;
                m_pfnFreeDxilBinary = nullptr;
                Warn(
                    "D3D11On12 ScorpiDxbcToDxil exports missing: error=%lu\n",
                    error);
                return HRESULT_FROM_WIN32(error ? error : ERROR_PROC_NOT_FOUND);
            }

            return S_OK;
        }

        ~ScorpiDxbcToDxilLoader()
        {
            if (m_hModule)
            {
                FreeLibrary(m_hModule);
                m_hModule = nullptr;
            }
        }
    };
    ScorpiDxbcToDxilLoader ScorpiDxbcToDxilLoader::s_this;

    static D3D12TranslationLayer::unique_batched_ptr<D3D12TranslationLayer::Shader>
    CreateUnderlyingShaderFromDDIImpl(
        Device* pDevice,
        const UINT* pShaderCode,
        const D3D11_1DDIARG_SIGNATURE_ENTRY2* pInputSignature,
        UINT NumInputSignatureElements,
        const D3D11_1DDIARG_SIGNATURE_ENTRY2* pOutputSignature,
        UINT NumOutputSignatureElements,
        const D3D11_1DDIARG_SIGNATURE_ENTRY2* pPatchConstantSignature,
        UINT NumPatchConstantSignatureElements) noexcept(false)
    {
        D3D12TranslationLayer::unique_batched_ptr<D3D12TranslationLayer::Shader>
            spUnderlying(nullptr, { pDevice->GetBatchedContext() });
        if (pShaderCode == nullptr)
        {
            return spUnderlying;
        }

        const SIZE_T bytecodeSize = ScorpiShaderByteSize(pShaderCode);
        std::unique_ptr<BYTE[]> spBytecode(new BYTE[bytecodeSize]);
        memcpy(spBytecode.get(), pShaderCode, bytecodeSize);

        D3D12TranslationLayer::SShaderDecls Decls;
        Decls.Parse(reinterpret_cast<const UINT*>(spBytecode.get()));
        Decls.m_NumSRVSpacesUsed = 1;

        std::vector<BYTE> signatureDump = BuildScorpiSignatureDump(
            pInputSignature,
            NumInputSignatureElements,
            pOutputSignature,
            NumOutputSignatureElements,
            pPatchConstantSignature,
            NumPatchConstantSignatureElements);
        void* pDxilBinary = nullptr;
        size_t dxilBinarySize = 0;
        char errorMessage[256] = {};
        ThrowFailure(ScorpiDxbcToDxilLoader::s_this.EnsureLoaded());
        const int status = ScorpiDxbcToDxilLoader::s_this.m_pfnCreateDxilBinary(
            pShaderCode,
            bytecodeSize,
            signatureDump.data(),
            signatureDump.size(),
            &pDxilBinary,
            &dxilBinarySize,
            errorMessage,
            ARRAYSIZE(errorMessage));
        HRESULT hr = ScorpiDxbcToDxilStatusToHResult(status);
        if (SUCCEEDED(hr) && dxilBinarySize > std::numeric_limits<UINT>::max())
        {
            hr = HRESULT_FROM_WIN32(ERROR_ARITHMETIC_OVERFLOW);
        }

        const UINT DxilSize = SUCCEEDED(hr) ? static_cast<UINT>(dxilBinarySize) : 0;
        UNREFERENCED_PARAMETER(errorMessage);
        CComHeapPtr<void> spDxil;
        if (SUCCEEDED(hr))
        {
            if (!spDxil.AllocateBytes(DxilSize))
            {
                ScorpiDxbcToDxilLoader::s_this.m_pfnFreeDxilBinary(pDxilBinary);
                throw std::bad_alloc();
            }
            memcpy(spDxil.m_pData, pDxilBinary, DxilSize);
        }
        ScorpiDxbcToDxilLoader::s_this.m_pfnFreeDxilBinary(pDxilBinary);
        ThrowFailure(hr);

        spUnderlying.reset(new D3D12TranslationLayer::Shader(
            &pDevice->GetImmediateContextNoFlush(),
            std::move(spBytecode),
            spDxil,
            DxilSize,
            std::move(Decls)));
        return spUnderlying;
    }

    D3D12TranslationLayer::unique_batched_ptr<D3D12TranslationLayer::Shader>
    CreateUnderlyingShaderFromDDI(
        Device* pDevice,
        const UINT* pShaderCode,
        const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSignatures) noexcept(false)
    {
        return CreateUnderlyingShaderFromDDIImpl(
            pDevice,
            pShaderCode,
            pSignatures ? pSignatures->pInputSignature : nullptr,
            pSignatures ? pSignatures->NumInputSignatureEntries : 0,
            pSignatures ? pSignatures->pOutputSignature : nullptr,
            pSignatures ? pSignatures->NumOutputSignatureEntries : 0,
            nullptr,
            0);
    }

    D3D12TranslationLayer::unique_batched_ptr<D3D12TranslationLayer::Shader>
    CreateUnderlyingShaderFromDDI(
        Device* pDevice,
        const UINT* pShaderCode,
        const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES* pSignatures) noexcept(false)
    {
        return CreateUnderlyingShaderFromDDIImpl(
            pDevice,
            pShaderCode,
            pSignatures ? pSignatures->pInputSignature : nullptr,
            pSignatures ? pSignatures->NumInputSignatureEntries : 0,
            pSignatures ? pSignatures->pOutputSignature : nullptr,
            pSignatures ? pSignatures->NumOutputSignatureEntries : 0,
            pSignatures ? pSignatures->pPatchConstantSignature : nullptr,
            pSignatures ? pSignatures->NumPatchConstantSignatureEntries : 0);
    }

    SIZE_T APIENTRY Device::CalcPrivateShaderSize(D3D10DDI_HDEVICE hDevice, _In_reads_(pShaderCode[1]) CONST UINT* pShaderCode, _In_ CONST D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSignatures)
    {
        D3D11on12_DDI_ENTRYPOINT_START();

        const SIZE_T shaderSize = T11On12VertexShader::CalcPrivateSize(pShaderCode, pSignatures);
#pragma warning( suppress : 4127 ) // conditional expression is constant
        D3D11on12_DDI_ENTRYPOINT_END_REPORT_HR_AND_RETURN_VALUE(hDevice, S_OK, shaderSize);
    }

    SIZE_T APIENTRY Device::CalcPrivateGeometryShaderWithStreamOutput(D3D10DDI_HDEVICE hDevice, _In_ CONST D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT* pCreateGeoShaderWithSO, _In_ CONST D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSignatures)
    {
        D3D11on12_DDI_ENTRYPOINT_START();

        const SIZE_T shaderSize = StreamOutShader::CalcPrivateSize(pCreateGeoShaderWithSO, pSignatures);
#pragma warning( suppress : 4127 ) // conditional expression is constant
        D3D11on12_DDI_ENTRYPOINT_END_REPORT_HR_AND_RETURN_VALUE(hDevice, S_OK, shaderSize);

    }

    SIZE_T APIENTRY Device::CalcPrivateTessellationShaderSize(D3D10DDI_HDEVICE hDevice, _In_reads_(pShaderCode[1]) CONST UINT* pShaderCode, _In_ CONST D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES* pSignatures)
    {
        D3D11on12_DDI_ENTRYPOINT_START();

        const SIZE_T shaderSize = T11On12HullShader::CalcPrivateSize(pShaderCode, pSignatures);
#pragma warning( suppress : 4127 ) // conditional expression is constant
        D3D11on12_DDI_ENTRYPOINT_END_REPORT_HR_AND_RETURN_VALUE(hDevice, S_OK, shaderSize);
    }

    VOID APIENTRY Device::DestroyShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader)
    {
        D3D11on12_DDI_ENTRYPOINT_START();

        T11On12VertexShader* pShader = Shader<ID3D11VertexShader>::CastFrom(hShader);
        pShader->~Shader();
        D3D11on12_DDI_ENTRYPOINT_END_AND_REPORT_HR(hDevice, S_OK);
    }

    HRESULT APIENTRY Device::RetrieveShaderComment(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER /*hShader*/, _Out_writes_z_(*CharacterCountIncludingNullTerminator) WCHAR * /*pBuffer*/, _Inout_ SIZE_T * /*CharacterCountIncludingNullTerminator*/)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        Device *pDevice = Device::CastFrom(hDevice);
        pDevice->ReportError(E_NOTIMPL);

        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(E_NOTIMPL);
    }

    void StreamOutShader::Create(Device* pDevice, THandle handle, const TDesc* pDesc, const TDDIDesc* pDDIDesc, const TSignatures* pSignatures) noexcept(false)
    {
        auto spUnderlying = (pDDIDesc->pShaderCode && pSignatures) ?
            CreateUnderlyingShaderFromDDI(pDevice, pDDIDesc->pShaderCode, pSignatures) :
            CreateUnderlyingShader(pDevice, pDDIDesc->pShaderCode ? pDesc : nullptr);
        new (handle.pDrvPrivate) StreamOutShader(pDevice, pDesc, pDDIDesc, pSignatures, std::move(spUnderlying)); // throw( _com_error, bad_alloc )
    }

    StreamOutShader::StreamOutShader(Device* pDevice, const TDesc* pDesc, const TDDIDesc* pDDIDesc, const TSignatures* pSignatures,
        D3D12TranslationLayer::unique_batched_ptr<D3D12TranslationLayer::Shader> spUnderlying) noexcept(false)
        : Shader(pDevice, std::move(spUnderlying)) // throw( _com_error, bad_alloc )
    {
        m_bIsStreamOutput = true;
        bool bIsGS = pDDIDesc->pShaderCode != nullptr;
        bool bHasAPISODecls = pDesc->pDeclaration != nullptr;
        bool bHasDDISODecls = pDDIDesc->pOutputStreamDecl != nullptr;
        if (bIsGS && pSignatures)
        {
            PopulateShaderSemanticsFromDDI(m_IOSemantics, pSignatures);
        }
        m_APISODecls.resize(pDesc->NumElements); // throw( bad_alloc )
        m_Strides.assign(pDesc->pBufferStrides, pDesc->pBufferStrides + pDesc->NumStrides); // throw( bad_alloc )
        if (bIsGS && bHasAPISODecls)
        {
            m_Semantics.reserve(pDesc->NumElements); // throw( bad_alloc )
        }
        if (bHasDDISODecls)
        {
            m_DDISODecls.resize(pDDIDesc->NumEntries); // throw( bad_alloc )
        }
        for (UINT i = 0; i < pDesc->NumElements; ++i)
        {
            if (bHasAPISODecls)
            {
                m_APISODecls[i] = reinterpret_cast<const D3D12_SO_DECLARATION_ENTRY*>(pDesc->pDeclaration)[i];
            }
            else
            {
                const auto& DDIDecl = pDDIDesc->pOutputStreamDecl[i];
                auto& APIDecl = m_APISODecls[i];
                APIDecl = {};
                APIDecl.Stream = DDIDecl.Stream;
                APIDecl.OutputSlot = static_cast<BYTE>(DDIDecl.OutputSlot);
                unsigned long firstComponent = 0;
                const bool hasComponent = _BitScanForward(&firstComponent, DDIDecl.RegisterMask) != 0;
                APIDecl.StartComponent = static_cast<BYTE>(hasComponent ? firstComponent : 0);
                APIDecl.ComponentCount = static_cast<BYTE>(
                    ((DDIDecl.RegisterMask & 0x1) ? 1u : 0u) +
                    ((DDIDecl.RegisterMask & 0x2) ? 1u : 0u) +
                    ((DDIDecl.RegisterMask & 0x4) ? 1u : 0u) +
                    ((DDIDecl.RegisterMask & 0x8) ? 1u : 0u));
            }

            // Null semantic indicates a gap
            if (bIsGS && bHasAPISODecls && m_APISODecls[i].SemanticName)
            {
                // When the GS is used to construct the stream out desc, we know the semantics are valid,
                // because we will provide the same bytecode to D3D12. Store them here now.
                m_Semantics.emplace_back(m_APISODecls[i].SemanticName); // throw( bad_alloc )
                m_APISODecls[i].SemanticName = m_Semantics.back().c_str();
            }
            else
            {
                if (bHasDDISODecls)
                {
                    m_DDISODecls[i] = pDDIDesc->pOutputStreamDecl[i];
                }
                // Semantic is late-filled by VS/DS output decl in GetDesc()
                m_APISODecls[i].SemanticName = nullptr;
            }
        }

        m_RasterizedStream = pDesc->RasterizedStream;
        // If the specified rasterized stream is not output by the shader
        // then change it to D3D12_SO_NO_RASTERIZED_STREAM.
        // D3D12 has tighter validation than D3D11 here.
        if (m_RasterizedStream != D3D12_SO_NO_RASTERIZED_STREAM)
        {
            UINT OutputStreamMask = 1; // If there's no underlying shader, then there's only 1 stream.
            if (m_pUnderlying)
            {
                OutputStreamMask = m_pUnderlying->OutputStreamMask();
            }
            if (0 == ((1 << m_RasterizedStream) & OutputStreamMask))
            {
                m_RasterizedStream = D3D12_SO_NO_RASTERIZED_STREAM;
            }
        }
    }

    D3D12_STREAM_OUTPUT_DESC StreamOutShader::ProduceDesc(T11On12VertexShader* pVS, T11On12DomainShader* pDS) noexcept
    {
        D3D12_STREAM_OUTPUT_DESC SODesc;
        SODesc.NumEntries = static_cast<UINT>(m_APISODecls.size());
        SODesc.pSODeclaration = m_APISODecls.data();
        SODesc.NumStrides = static_cast<UINT>(m_Strides.size());
        SODesc.pBufferStrides = m_Strides.data();
        SODesc.RasterizedStream = m_RasterizedStream;

        if (m_Semantics.capacity() > 0)
        {
            // Semantics came from the GS
            return SODesc;
        }

        auto MakeUnused = [](D3D12_SO_DECLARATION_ENTRY& APIDecl)
        {
            // Treat it as more gap at the API
            APIDecl.SemanticName = nullptr;
            APIDecl.SemanticIndex = 0;
        };
        auto MakeAllUnused = [this, &MakeUnused]()
        {
            for (auto& APIDecl : m_APISODecls) { MakeUnused(APIDecl); }
        };

        // Find the semantics in the VS/DS output signature
        const D3D11_SIGNATURE_PARAMETER* pParameters = nullptr;
        UINT NumParameters = 0;
        if (m_pUnderlying && !m_DDISODecls.empty())
        {
            NumParameters = m_IOSemantics.m_OutputSignature.GetParameters(&pParameters);
        }
        else if (pDS)
        {
            NumParameters = pDS->m_IOSemantics.m_OutputSignature.GetParameters(&pParameters);
        }
        else if (pVS)
        {
            NumParameters = pVS->m_IOSemantics.m_OutputSignature.GetParameters(&pParameters);
        }
        else
        {
            MakeAllUnused();
            return SODesc;
        }

        // API and DDI decls might be different sizes, because the DDI only allows gaps 4 components at a time
        // Walk the DDI decls, and increment the API decl when: 1. We have a non-gap, or
        // 2. When we've consumed all the DDI decls related to an API gap
        size_t CurrentAPIDecl = 0, CurrentDDIDecl = 0;
        UINT CurrentGapOffset = 0;
        for (; CurrentAPIDecl < m_APISODecls.size() && CurrentDDIDecl < m_DDISODecls.size(); ++CurrentDDIDecl)
        {
            auto& APIDecl = m_APISODecls[CurrentAPIDecl];
            auto& DDIDecl = m_DDISODecls[CurrentDDIDecl];
            if (DDIDecl.RegisterIndex == D3D11_SO_DDI_REGISTER_INDEX_DENOTING_GAP)
            {
                assert(APIDecl.SemanticName == nullptr);
                ULONG GapSize = 0;
                unsigned char BitScanResult = _BitScanForward(&GapSize, DDIDecl.RegisterMask + 1);
                UNREFERENCED_PARAMETER(BitScanResult);
                assert(BitScanResult != 0);
                CurrentGapOffset += GapSize;
                if (CurrentGapOffset == APIDecl.ComponentCount)
                {
                    ++CurrentAPIDecl;
                    CurrentGapOffset = 0;
                }
                continue;
            }
            else
            {
                // Iteration should match up these descs
                assert(APIDecl.OutputSlot == DDIDecl.OutputSlot);
                assert(APIDecl.Stream == DDIDecl.Stream);

                UINT Register = DDIDecl.RegisterIndex;
                UINT RegisterMask = DDIDecl.RegisterMask;

                // It's only a matching semantic if the semantic covers at least
                // the components required by the register mask
                auto iter = std::find_if(pParameters, pParameters + NumParameters,
                    [=](D3D11_SIGNATURE_PARAMETER const& Param)
                {
                    return Param.Register == Register &&
                        (Param.Mask & RegisterMask) == RegisterMask;
                });

                if (iter == pParameters + NumParameters)
                {
                    MakeUnused(APIDecl);
                }
                else
                {
                    APIDecl.SemanticName = iter->SemanticName;
                    APIDecl.SemanticIndex = iter->SemanticIndex;
                }
                ++CurrentAPIDecl;
            }
        }

        return SODesc;
    }

    inline SIZE_T TRANSLATION_API StreamOutShader::CalcPrivateSize(const TDDIDesc*, const TSignatures*)
    {
        return sizeof(StreamOutShader);
    }

    void ConvertShaderToDxil(
        Device* pDevice, std::unique_ptr<BYTE[]>& spBytecode, SIZE_T bytecodeSize, bool bInterfaces,
        D3D12TranslationLayer::unique_batched_ptr<D3D12TranslationLayer::Shader>& spCreatedShader) noexcept(false)
    {
        const DXBCHash* pHash = nullptr;
        D3D12TranslationLayer::SShaderDecls Decls;
        {
            // Parse the original DXBC bytecode to get the shader decls
            CDXBCParser DXBCParser;
            ThrowFailure(DXBCParser.ReadDXBCAssumingValidSize(spBytecode.get()));
            UINT BlobIndex = DXBCParser.FindNextMatchingBlob(DXBC_GenericShaderEx, 0);
            if (DXBC_BLOB_NOT_FOUND == BlobIndex)
            {
                BlobIndex = DXBCParser.FindNextMatchingBlob(DXBC_GenericShader, 0);
            }
            if (DXBC_BLOB_NOT_FOUND == BlobIndex)
            {
                ThrowFailure(E_FAIL);
            }
            pHash = DXBCParser.GetHash();
            const UINT* pDriverBytecode = (const UINT *)DXBCParser.GetBlob(BlobIndex);
            Decls.Parse(pDriverBytecode);
        }

        auto pCache = pDevice->GetShaderCache();
        CComHeapPtr<void> spDxil;
        UINT DxilSize = 0;
        if (pCache)
        {
            SIZE_T DxilSizeSizeT = 0;
            if (SUCCEEDED(pCache->Load(pHash->Digest, nullptr, &DxilSizeSizeT)))
            {
                if (!spDxil.AllocateBytes(DxilSizeSizeT))
                {
                    throw std::bad_alloc();
                }
                ThrowFailure(pCache->Load(pHash->Digest, spDxil.m_pData, &DxilSizeSizeT));
                DxilSize = (UINT)DxilSizeSizeT;
            }
        }
        if (spDxil.m_pData == nullptr)
        {
            CComPtr<IDxbcConverter> spConverter;
            ThrowFailure(pfnDxcCreateInstance(CLSID_DxbcConverter, IID_PPV_ARGS(&spConverter)));

            ThrowFailure(spConverter->Convert(spBytecode.get(), (UINT)bytecodeSize, nullptr, &spDxil, &DxilSize, nullptr));

#if 0
            static UniqueHMODULE hDXIL(L"dxil.dll");
            if (hDXIL)
            {
                auto pfnCreateValidator = reinterpret_cast<decltype(&DxcCreateInstance)>(GetProcAddress(hDXIL, "DxcCreateInstance"));
                CComPtr<IDxcValidator> spValidator;
                ThrowFailure(pfnCreateValidator(CLSID_DxcValidator, IID_PPV_ARGS(&spValidator)));
                struct Blob : IDxcBlob
                {
                    void* pBlob;
                    UINT Size;
                    Blob(void* p, UINT s) : pBlob(p), Size(s) { }
                    STDMETHOD(QueryInterface)(REFIID, void** ppv) { *ppv = this; return S_OK; }
                    STDMETHOD_(ULONG, AddRef)() { return 1; }
                    STDMETHOD_(ULONG, Release)() { return 0; }
                    STDMETHOD_(void*, GetBufferPointer)() override { return pBlob; }
                    STDMETHOD_(SIZE_T, GetBufferSize)() override { return Size; }
                } Blob = { spDxil.m_pData, DxilSize };
                CComPtr<IDxcOperationResult> spResult;
                ThrowFailure(spValidator->Validate(&Blob, 0, &spResult));
                HRESULT hrStatus = S_OK;
                ThrowFailure(spResult->GetStatus(&hrStatus));
                assert(SUCCEEDED(hrStatus));
            }
#endif

            if (pCache)
            {
                (void)pCache->Store(pHash->Digest, spDxil.m_pData, DxilSize);
            }
        }

        if (bInterfaces)
        {
            Decls.m_NumCBs = 15;
            Decls.m_NumSamplers = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
            Decls.m_ResourceDecls.resize(D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, D3D12TranslationLayer::RESOURCE_DIMENSION::UNKNOWN);
            Decls.m_bUsesInterfaces = true;
        }
        Decls.m_NumSRVSpacesUsed = 1;

        if (bInterfaces)
        {
            // Pull out the DXIL validation info to figure out how many SRVs need to be bound
            CDXBCParser DXBCParser;
            ThrowFailure(DXBCParser.ReadDXBCAssumingValidSize(spDxil.m_pData));

#define DXBC_FOURCC(ch0, ch1, ch2, ch3)                              \
            ((UINT)(BYTE)(ch0) | ((UINT)(BYTE)(ch1) << 8) |   \
            ((UINT)(BYTE)(ch2) << 16) | ((UINT)(BYTE)(ch3) << 24 ))

            const UINT DXBC_PipelineStateValidation = DXBC_FOURCC('P','S','V','0');
            UINT BlobIndex = DXBCParser.FindNextMatchingBlob((DXBCFourCC)DXBC_PipelineStateValidation);
            if (DXBC_BLOB_NOT_FOUND != BlobIndex)
            {
                const void* pValidationBits = DXBCParser.GetBlob(BlobIndex);
                UINT ValidationBitsSize = DXBCParser.GetBlobSize(BlobIndex);
                DxilPipelineStateValidation Validation;
                Validation.InitFromPSV0(pValidationBits, ValidationBitsSize);

                for (UINT i = 0; i < Validation.GetBindCount(); ++i)
                {
                    auto pResource = Validation.GetPSVResourceBindInfo0(i);
                    if (pResource->ResType == (UINT)PSVResourceType::SRVRaw ||
                        pResource->ResType == (UINT)PSVResourceType::SRVTyped ||
                        pResource->ResType == (UINT)PSVResourceType::SRVStructured)
                    {
                        Decls.m_NumSRVSpacesUsed = std::max(Decls.m_NumSRVSpacesUsed, pResource->Space + 1);
                    }
                }
            }
        }

        spCreatedShader.reset(new D3D12TranslationLayer::Shader(
            &pDevice->GetImmediateContextNoFlush(), std::move(spBytecode), spDxil, DxilSize, std::move(Decls)));
    }

    void ShaderCache::Create(D3D10DDI_HDEVICE hDevice, D3DWDDM2_2DDI_HCACHESESSION hThis, D3DWDDM2_2DDI_HRTCACHESESSION hRTSession)
    {
        new (hThis.pDrvPrivate) ShaderCache(Device::CastFrom(hDevice), hRTSession);
    }

    _Use_decl_annotations_
    HRESULT ShaderCache::Load(const BYTE* pHash, void* pValue, SIZE_T* pValueSize)
    {
        return m_parentDevice.GetRuntimeCallbacks()->pfnShaderCacheGetValueCb(
            m_hRTCacheSession, reinterpret_cast<const D3DWDDM2_2DDI_SHADERCACHE_HASH*>(pHash), pHash, 16, pValue, pValueSize);
    }

    _Use_decl_annotations_
    HRESULT ShaderCache::Store(const BYTE* pHash, const void* pValue, SIZE_T ValueSize)
    {
        return m_parentDevice.GetRuntimeCallbacks()->pfnShaderCacheStoreValueCb(
            m_hRTCacheSession, reinterpret_cast<const D3DWDDM2_2DDI_SHADERCACHE_HASH*>(pHash), pHash, 16, pValue, ValueSize);
    }
}
