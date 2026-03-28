#include <windows.h>
#include <wrl.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <dcomp.h>
#include <d3dcompiler.h>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;

static constexpr UINT BUF_CNT = 2;
static constexpr UINT MAX_VERTS = 48;
static constexpr UINT MSAA_SAMPLES = 4;

struct color_t { float r, g, b, a; };

static constexpr color_t crosshair_rgba = { 0.0f, 1.0f, 1.0f, 1.0f };
static constexpr color_t outline_rgba = { 0.0f, 0.0f, 0.0f, 1.0f };

static constexpr float crosshair_length = 6.0f;
static constexpr float crosshair_thickness = 2.50f;
static constexpr float crosshair_outline = 1.0f;
static constexpr float crosshair_gap = 2.0f;

static constexpr int WINDOW_W = 50;
static constexpr int WINDOW_H = 50;

static HWND g_hwnd = nullptr;
static bool g_needResize = false;
static UINT g_newWidth = 0;
static UINT g_newHeight = 0;
static float g_winW = static_cast<float>(WINDOW_W);
static float g_winH = static_cast<float>(WINDOW_H);

static const char g_hlsl[] = R"(
struct VSIn  { float2 pos : POSITION; float4 col : COLOR; };
struct VSOut { float4 pos : SV_POSITION; float4 col : COLOR; };

VSOut VSMain(VSIn v)
{
    VSOut o;
    o.pos = float4(v.pos, 0.0f, 1.0f);
    o.col = v.col;
    return o;
}

float4 PSMain(VSOut i) : SV_TARGET
{
    return float4(i.col.rgb * i.col.a, i.col.a);
}
)";

struct Vertex
{
	float x, y;
	float r, g, b, a;
};

static float ToNdcX(float px)
{
	return (px / g_winW) * 2.0f - 1.0f;
}

static float ToNdcY(float py)
{
	return -((py / g_winH) * 2.0f - 1.0f);
}

static void PushQuad(Vertex* buf, UINT& idx, float l, float t, float r, float b, float cr, float cg, float cb, float ca)
{
	_ASSERT(idx + 6 <= MAX_VERTS);

	buf[idx++] = { ToNdcX(l), ToNdcY(t), cr, cg, cb, ca };
	buf[idx++] = { ToNdcX(r), ToNdcY(t), cr, cg, cb, ca };
	buf[idx++] = { ToNdcX(l), ToNdcY(b), cr, cg, cb, ca };
	buf[idx++] = { ToNdcX(r), ToNdcY(t), cr, cg, cb, ca };
	buf[idx++] = { ToNdcX(r), ToNdcY(b), cr, cg, cb, ca };
	buf[idx++] = { ToNdcX(l), ToNdcY(b), cr, cg, cb, ca };
}

static void BuildVertices(Vertex* v, UINT& n)
{
	n = 0;

	const float cx = g_winW * 0.5f;
	const float cy = g_winH * 0.5f;
	const float len = crosshair_length;
	const float thk = crosshair_thickness;
	const float out = crosshair_outline;
	const float gap = crosshair_gap;

	const float cr = crosshair_rgba.r;
	const float cg = crosshair_rgba.g;
	const float cb = crosshair_rgba.b;
	const float ca = crosshair_rgba.a;

	const float or_ = outline_rgba.r;
	const float og = outline_rgba.g;
	const float ob_ = outline_rgba.b;
	const float oa = outline_rgba.a;

	PushQuad(v, n, cx - thk * 0.5f - out, cy - len - out, cx + thk * 0.5f + out, cy - gap + out, or_, og, ob_, oa);
	PushQuad(v, n, cx - thk * 0.5f - out, cy + gap - out, cx + thk * 0.5f + out, cy + len + out, or_, og, ob_, oa);
	PushQuad(v, n, cx - len - out, cy - thk * 0.5f - out, cx - gap + out, cy + thk * 0.5f + out, or_, og, ob_, oa);
	PushQuad(v, n, cx + gap - out, cy - thk * 0.5f - out, cx + len + out, cy + thk * 0.5f + out, or_, og, ob_, oa);

	PushQuad(v, n, cx - thk * 0.5f, cy - len, cx + thk * 0.5f, cy - gap, cr, cg, cb, ca);
	PushQuad(v, n, cx - thk * 0.5f, cy + gap, cx + thk * 0.5f, cy + len, cr, cg, cb, ca);
	PushQuad(v, n, cx - len, cy - thk * 0.5f, cx - gap, cy + thk * 0.5f, cr, cg, cb, ca);
	PushQuad(v, n, cx + gap, cy - thk * 0.5f, cx + len, cy + thk * 0.5f, cr, cg, cb, ca);
}

static void Fatal(const wchar_t* msg)
{
	MessageBoxW(nullptr, msg, L"Overlay Error", MB_ICONERROR | MB_OK);
}

struct D3D12Ctx
{
	ComPtr<ID3D12Device> device;
	ComPtr<ID3D12CommandQueue> queue;
	ComPtr<ID3D12Fence> fence;
	HANDLE fenceEvent = nullptr;
	UINT64 fenceValue = 1;

	bool WaitIdle()
	{
		if (FAILED(queue->Signal(fence.Get(), fenceValue)))
			return false;

		if (fence->GetCompletedValue() < fenceValue)
		{
			if (FAILED(fence->SetEventOnCompletion(fenceValue, fenceEvent)))
				return false;

			WaitForSingleObject(fenceEvent, INFINITE);
		}

		++fenceValue;
		return true;
	}
};

static bool InitD3D12Ctx(D3D12Ctx& ctx, ComPtr<IDXGIFactory4>& factory)
{
	if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
	{
		Fatal(L"CreateDXGIFactory2 failed.");
		return false;
	}

	ComPtr<IDXGIAdapter1> adapter;

	for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
	{
		DXGI_ADAPTER_DESC1 desc{};
		adapter->GetDesc1(&desc);

		if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
		{
			adapter.Reset();
			continue;
		}

		if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr)))
		{
			break;
		}

		adapter.Reset();
	}

	if (!adapter)
	{
		Fatal(L"No suitable D3D12 adapter found.");
		return false;
	}

	if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&ctx.device))))
	{
		Fatal(L"D3D12CreateDevice failed.");
		return false;
	}

	D3D12_COMMAND_QUEUE_DESC qd{};
	qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;

	if (FAILED(ctx.device->CreateCommandQueue(&qd, IID_PPV_ARGS(&ctx.queue))))
	{
		Fatal(L"CreateCommandQueue failed.");
		return false;
	}

	if (FAILED(ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&ctx.fence))))
	{
		Fatal(L"CreateFence failed.");
		return false;
	}

	ctx.fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

	if (!ctx.fenceEvent)
	{
		Fatal(L"CreateEvent failed.");
		return false;
	}

	return true;
}

struct SwapResources
{
	ComPtr<IDXGISwapChain3> chain;
	ComPtr<ID3D12Resource> buffers[BUF_CNT];
	ComPtr<ID3D12DescriptorHeap> rtvHeap;
	UINT rtvStride = 0;
	UINT width = 0;
	UINT height = 0;
};

static bool AcquireSwapRTVs(SwapResources& sw, ID3D12Device* dev)
{
	D3D12_CPU_DESCRIPTOR_HANDLE h = sw.rtvHeap->GetCPUDescriptorHandleForHeapStart();

	for (UINT i = 0; i < BUF_CNT; ++i)
	{
		sw.buffers[i].Reset();

		if (FAILED(sw.chain->GetBuffer(i, IID_PPV_ARGS(&sw.buffers[i]))))
		{
			Fatal(L"GetBuffer failed.");
			return false;
		}

		dev->CreateRenderTargetView(sw.buffers[i].Get(), nullptr, h);
		h.ptr += sw.rtvStride;
	}

	return true;
}

static bool InitSwapResources(SwapResources& sw, D3D12Ctx& ctx, IDXGIFactory4* factory, UINT w, UINT h)
{
	sw.width = w;
	sw.height = h;

	DXGI_SWAP_CHAIN_DESC1 sd{};
	sd.Width = w;
	sd.Height = h;
	sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.BufferCount = BUF_CNT;
	sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
	sd.SampleDesc.Count = 1;

	ComPtr<IDXGISwapChain1> sc1;

	if (FAILED(factory->CreateSwapChainForComposition(ctx.queue.Get(), &sd, nullptr, &sc1)))
	{
		Fatal(L"CreateSwapChainForComposition failed.");
		return false;
	}

	if (FAILED(sc1.As(&sw.chain)))
	{
		Fatal(L"IDXGISwapChain3 query failed.");
		return false;
	}

	D3D12_DESCRIPTOR_HEAP_DESC hd{};
	hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	hd.NumDescriptors = BUF_CNT;

	if (FAILED(ctx.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&sw.rtvHeap))))
	{
		Fatal(L"CreateDescriptorHeap (RTV) failed.");
		return false;
	}

	sw.rtvStride = ctx.device->GetDescriptorHandleIncrementSize(
		D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

	return AcquireSwapRTVs(sw, ctx.device.Get());
}

static bool ResizeSwap(SwapResources& sw, D3D12Ctx& ctx, UINT w, UINT h)
{
	for (UINT i = 0; i < BUF_CNT; ++i)
		sw.buffers[i].Reset();

	if (FAILED(sw.chain->ResizeBuffers(
		BUF_CNT, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, 0)))
	{
		Fatal(L"ResizeBuffers failed.");
		return false;
	}

	sw.width = w;
	sw.height = h;

	return AcquireSwapRTVs(sw, ctx.device.Get());
}

struct MsaaResources
{
	ComPtr<ID3D12Resource> rt;
	ComPtr<ID3D12DescriptorHeap> rtvHeap;
	UINT samples = 1;
};

static bool InitMsaaResources(MsaaResources& msaa, D3D12Ctx& ctx, const SwapResources& sw, UINT requested)
{
	msaa.rt.Reset();
	msaa.rtvHeap.Reset();
	msaa.samples = 1;

	if (requested > 1)
	{
		D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS ql{};
		ql.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		ql.SampleCount = requested;

		if (SUCCEEDED(ctx.device->CheckFeatureSupport(
			D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &ql, sizeof(ql)))
			&& ql.NumQualityLevels > 0)
		{
			msaa.samples = requested;
		}
	}

	if (msaa.samples == 1)
		return true;

	D3D12_HEAP_PROPERTIES hp{};
	hp.Type = D3D12_HEAP_TYPE_DEFAULT;

	D3D12_RESOURCE_DESC rd{};
	rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	rd.Width = sw.width;
	rd.Height = sw.height;
	rd.DepthOrArraySize = 1;
	rd.MipLevels = 1;
	rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	rd.SampleDesc.Count = msaa.samples;
	rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

	D3D12_CLEAR_VALUE cv{};
	cv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

	if (FAILED(ctx.device->CreateCommittedResource(
		&hp, D3D12_HEAP_FLAG_NONE, &rd,
		D3D12_RESOURCE_STATE_RENDER_TARGET, &cv,
		IID_PPV_ARGS(&msaa.rt))))
	{
		Fatal(L"MSAA render target creation failed.");
		return false;
	}

	D3D12_DESCRIPTOR_HEAP_DESC hd{};
	hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	hd.NumDescriptors = 1;

	if (FAILED(ctx.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&msaa.rtvHeap))))
	{
		Fatal(L"MSAA RTV heap creation failed.");
		return false;
	}

	ctx.device->CreateRenderTargetView(
		msaa.rt.Get(), nullptr,
		msaa.rtvHeap->GetCPUDescriptorHandleForHeapStart());

	return true;
}

struct RenderResources
{
	ComPtr<ID3D12RootSignature> rootSig;
	ComPtr<ID3D12PipelineState> pso;
	ComPtr<ID3D12Resource> vertBuf;
	D3D12_VERTEX_BUFFER_VIEW vbView{};
	UINT numVerts = 0;
	ComPtr<ID3D12CommandAllocator> cmdAlloc[BUF_CNT];
	ComPtr<ID3D12GraphicsCommandList> cmdList;
	UINT64 frameFenceValues[BUF_CNT]{};
};

static bool CompileShader(const char* entry, const char* target, ComPtr<ID3DBlob>& out)
{
	ComPtr<ID3DBlob> err;

	if (FAILED(D3DCompile(
		g_hlsl, sizeof(g_hlsl) - 1,
		nullptr, nullptr, nullptr,
		entry, target,
		D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
		&out, &err)))
	{
		if (err)
			OutputDebugStringA(static_cast<char*>(err->GetBufferPointer()));

		Fatal(L"Shader compilation failed. See debug output for details.");
		return false;
	}

	return true;
}

static bool UploadVertexBuffer(RenderResources& rr, D3D12Ctx& ctx, const Vertex* verts, UINT numVerts)
{
	const UINT vbSize = numVerts * sizeof(Vertex);

	D3D12_HEAP_PROPERTIES uploadHp{};
	uploadHp.Type = D3D12_HEAP_TYPE_UPLOAD;

	D3D12_RESOURCE_DESC uploadRd{};
	uploadRd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	uploadRd.Width = vbSize;
	uploadRd.Height = 1;
	uploadRd.DepthOrArraySize = 1;
	uploadRd.MipLevels = 1;
	uploadRd.Format = DXGI_FORMAT_UNKNOWN;
	uploadRd.SampleDesc.Count = 1;
	uploadRd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

	ComPtr<ID3D12Resource> upload;

	if (FAILED(ctx.device->CreateCommittedResource(
		&uploadHp, D3D12_HEAP_FLAG_NONE, &uploadRd,
		D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
		IID_PPV_ARGS(&upload))))
	{
		Fatal(L"Upload buffer creation failed.");
		return false;
	}

	void* mapped = nullptr;
	D3D12_RANGE rng{};

	if (FAILED(upload->Map(0, &rng, &mapped)))
	{
		Fatal(L"Upload buffer map failed.");
		return false;
	}

	memcpy(mapped, verts, vbSize);
	upload->Unmap(0, nullptr);

	rr.vertBuf.Reset();

	D3D12_HEAP_PROPERTIES defaultHp{};
	defaultHp.Type = D3D12_HEAP_TYPE_DEFAULT;

	D3D12_RESOURCE_DESC defaultRd{};
	defaultRd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	defaultRd.Width = vbSize;
	defaultRd.Height = 1;
	defaultRd.DepthOrArraySize = 1;
	defaultRd.MipLevels = 1;
	defaultRd.Format = DXGI_FORMAT_UNKNOWN;
	defaultRd.SampleDesc.Count = 1;
	defaultRd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

	if (FAILED(ctx.device->CreateCommittedResource(
		&defaultHp, D3D12_HEAP_FLAG_NONE, &defaultRd,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
		IID_PPV_ARGS(&rr.vertBuf))))
	{
		Fatal(L"Vertex buffer creation failed.");
		return false;
	}

	if (FAILED(rr.cmdAlloc[0]->Reset()) ||
		FAILED(rr.cmdList->Reset(rr.cmdAlloc[0].Get(), nullptr)))
	{
		Fatal(L"Command reset for vertex buffer upload failed.");
		return false;
	}

	rr.cmdList->CopyBufferRegion(rr.vertBuf.Get(), 0, upload.Get(), 0, vbSize);

	D3D12_RESOURCE_BARRIER b{};
	b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	b.Transition.pResource = rr.vertBuf.Get();
	b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
	b.Transition.StateAfter = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
	b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

	rr.cmdList->ResourceBarrier(1, &b);

	if (FAILED(rr.cmdList->Close()))
	{
		Fatal(L"Command list close (vertex buffer) failed.");
		return false;
	}

	ID3D12CommandList* lists[] = { rr.cmdList.Get() };
	ctx.queue->ExecuteCommandLists(1, lists);

	if (!ctx.WaitIdle())
	{
		Fatal(L"WaitIdle after vertex buffer upload failed.");
		return false;
	}

	rr.vbView.BufferLocation = rr.vertBuf->GetGPUVirtualAddress();
	rr.vbView.SizeInBytes = vbSize;
	rr.vbView.StrideInBytes = sizeof(Vertex);
	rr.numVerts = numVerts;

	return true;
}

static bool InitRenderResources(RenderResources& rr, D3D12Ctx& ctx, const MsaaResources& msaa)
{
	ComPtr<ID3DBlob> vsBlob;
	ComPtr<ID3DBlob> psBlob;

	if (!CompileShader("VSMain", "vs_5_0", vsBlob))
		return false;

	if (!CompileShader("PSMain", "ps_5_0", psBlob))
		return false;

	D3D12_SHADER_BYTECODE vsBc = { vsBlob->GetBufferPointer(), vsBlob->GetBufferSize() };
	D3D12_SHADER_BYTECODE psBc = { psBlob->GetBufferPointer(), psBlob->GetBufferSize() };

	{
		D3D12_ROOT_SIGNATURE_DESC rsd{};
		rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

		ComPtr<ID3DBlob> sig;
		ComPtr<ID3DBlob> sigErr;

		if (FAILED(D3D12SerializeRootSignature(
			&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &sigErr)))
		{
			Fatal(L"SerializeRootSignature failed.");
			return false;
		}

		if (FAILED(ctx.device->CreateRootSignature(
			0, sig->GetBufferPointer(), sig->GetBufferSize(),
			IID_PPV_ARGS(&rr.rootSig))))
		{
			Fatal(L"CreateRootSignature failed.");
			return false;
		}
	}

	D3D12_INPUT_ELEMENT_DESC layout[] =
	{
		{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
	};

	D3D12_BLEND_DESC bd{};
	bd.RenderTarget[0].BlendEnable = TRUE;
	bd.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
	bd.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
	bd.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
	bd.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
	bd.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
	bd.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
	bd.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

	D3D12_RASTERIZER_DESC rastDesc{};
	rastDesc.FillMode = D3D12_FILL_MODE_SOLID;
	rastDesc.CullMode = D3D12_CULL_MODE_NONE;
	rastDesc.DepthClipEnable = TRUE;
	rastDesc.MultisampleEnable = (msaa.samples > 1) ? TRUE : FALSE;

	D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
	pd.pRootSignature = rr.rootSig.Get();
	pd.VS = vsBc;
	pd.PS = psBc;
	pd.InputLayout = { layout, _countof(layout) };
	pd.BlendState = bd;
	pd.RasterizerState = rastDesc;
	pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pd.NumRenderTargets = 1;
	pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
	pd.SampleDesc.Count = msaa.samples;
	pd.SampleMask = UINT_MAX;

	if (FAILED(ctx.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&rr.pso))))
	{
		Fatal(L"CreateGraphicsPipelineState failed.");
		return false;
	}

	for (UINT i = 0; i < BUF_CNT; ++i)
	{
		if (FAILED(ctx.device->CreateCommandAllocator(
			D3D12_COMMAND_LIST_TYPE_DIRECT,
			IID_PPV_ARGS(&rr.cmdAlloc[i]))))
		{
			Fatal(L"CreateCommandAllocator failed.");
			return false;
		}
	}

	if (FAILED(ctx.device->CreateCommandList(
		0, D3D12_COMMAND_LIST_TYPE_DIRECT,
		rr.cmdAlloc[0].Get(), nullptr,
		IID_PPV_ARGS(&rr.cmdList))))
	{
		Fatal(L"CreateCommandList failed.");
		return false;
	}

	if (FAILED(rr.cmdList->Close()))
	{
		Fatal(L"Initial command list close failed.");
		return false;
	}

	Vertex verts[MAX_VERTS]{};
	UINT count = 0;
	BuildVertices(verts, count);

	return UploadVertexBuffer(rr, ctx, verts, count);
}

static bool RebuildVertexBuffer(RenderResources& rr, D3D12Ctx& ctx)
{
	Vertex verts[MAX_VERTS]{};
	UINT count = 0;
	BuildVertices(verts, count);
	return UploadVertexBuffer(rr, ctx, verts, count);
}

static void RecordAndPresent(RenderResources& rr, SwapResources& sw, MsaaResources& msaa, D3D12Ctx& ctx)
{
	const UINT fi = sw.chain->GetCurrentBackBufferIndex();

	if (ctx.fence->GetCompletedValue() < rr.frameFenceValues[fi])
	{
		ctx.fence->SetEventOnCompletion(rr.frameFenceValues[fi], ctx.fenceEvent);
		WaitForSingleObject(ctx.fenceEvent, INFINITE);
	}

	rr.cmdAlloc[fi]->Reset();
	rr.cmdList->Reset(rr.cmdAlloc[fi].Get(), rr.pso.Get());

	const D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)sw.width, (float)sw.height, 0.0f, 1.0f };
	const D3D12_RECT     scissor = { 0, 0, (LONG)sw.width, (LONG)sw.height };
	const FLOAT          clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

	if (msaa.samples > 1)
	{
		D3D12_CPU_DESCRIPTOR_HANDLE msaaRtv =
			msaa.rtvHeap->GetCPUDescriptorHandleForHeapStart();

		rr.cmdList->ClearRenderTargetView(msaaRtv, clear, 0, nullptr);
		rr.cmdList->OMSetRenderTargets(1, &msaaRtv, FALSE, nullptr);
		rr.cmdList->SetGraphicsRootSignature(rr.rootSig.Get());
		rr.cmdList->RSSetViewports(1, &vp);
		rr.cmdList->RSSetScissorRects(1, &scissor);
		rr.cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		rr.cmdList->IASetVertexBuffers(0, 1, &rr.vbView);
		rr.cmdList->DrawInstanced(rr.numVerts, 1, 0, 0);

		D3D12_RESOURCE_BARRIER bars[2]{};

		bars[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		bars[0].Transition.pResource = msaa.rt.Get();
		bars[0].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
		bars[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
		bars[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

		bars[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		bars[1].Transition.pResource = sw.buffers[fi].Get();
		bars[1].Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
		bars[1].Transition.StateAfter = D3D12_RESOURCE_STATE_RESOLVE_DEST;
		bars[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

		rr.cmdList->ResourceBarrier(2, bars);

		rr.cmdList->ResolveSubresource(
			sw.buffers[fi].Get(), 0,
			msaa.rt.Get(), 0,
			DXGI_FORMAT_R8G8B8A8_UNORM);

		bars[0].Transition.StateBefore = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
		bars[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
		bars[1].Transition.StateBefore = D3D12_RESOURCE_STATE_RESOLVE_DEST;
		bars[1].Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;

		rr.cmdList->ResourceBarrier(2, bars);
	}
	else
	{
		D3D12_CPU_DESCRIPTOR_HANDLE rtv =
			sw.rtvHeap->GetCPUDescriptorHandleForHeapStart();
		rtv.ptr += static_cast<SIZE_T>(fi) * sw.rtvStride;

		D3D12_RESOURCE_BARRIER b{};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = sw.buffers[fi].Get();
		b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
		b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

		rr.cmdList->ResourceBarrier(1, &b);
		rr.cmdList->ClearRenderTargetView(rtv, clear, 0, nullptr);
		rr.cmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
		rr.cmdList->SetGraphicsRootSignature(rr.rootSig.Get());
		rr.cmdList->RSSetViewports(1, &vp);
		rr.cmdList->RSSetScissorRects(1, &scissor);
		rr.cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		rr.cmdList->IASetVertexBuffers(0, 1, &rr.vbView);
		rr.cmdList->DrawInstanced(rr.numVerts, 1, 0, 0);

		b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
		b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;

		rr.cmdList->ResourceBarrier(1, &b);
	}

	rr.cmdList->Close();

	ID3D12CommandList* lists[] = { rr.cmdList.Get() };
	ctx.queue->ExecuteCommandLists(1, lists);
	sw.chain->Present(1, 0);

	rr.frameFenceValues[fi] = ctx.fenceValue;
	ctx.queue->Signal(ctx.fence.Get(), ctx.fenceValue++);
}

static void PrimeAllFrames(RenderResources& rr, SwapResources& sw, MsaaResources& msaa, D3D12Ctx& ctx)
{
	for (UINT i = 0; i < BUF_CNT; ++i)
		RecordAndPresent(rr, sw, msaa, ctx);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept
{
	switch (msg)
	{
	case WM_CLOSE:
		DestroyWindow(hwnd);
		return 0;

	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;

	case WM_DISPLAYCHANGE:
	{
		const int dsw = GetSystemMetrics(SM_CXSCREEN);
		const int dsh = GetSystemMetrics(SM_CYSCREEN);

		RECT wr{};
		GetWindowRect(hwnd, &wr);

		SetWindowPos(
			hwnd, HWND_TOPMOST,
			(dsw - (wr.right - wr.left)) / 2,
			(dsh - (wr.bottom - wr.top)) / 2,
			0, 0,
			SWP_NOSIZE | SWP_NOACTIVATE);
	}
	return 0;

	case WM_DPICHANGED:
	{
		const RECT* r = reinterpret_cast<const RECT*>(lp);
		g_newWidth = static_cast<UINT>(r->right - r->left);
		g_newHeight = static_cast<UINT>(r->bottom - r->top);

		SetWindowPos(
			hwnd, HWND_TOPMOST,
			r->left, r->top,
			static_cast<int>(g_newWidth),
			static_cast<int>(g_newHeight),
			SWP_NOACTIVATE);

		g_needResize = true;
	}
	return 0;
	}

	return DefWindowProcW(hwnd, msg, wp, lp);
}

static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD ev, HWND hwnd, LONG, LONG, DWORD, DWORD)
{
	if (ev == EVENT_SYSTEM_FOREGROUND && hwnd != g_hwnd && g_hwnd)
	{
		SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	}
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	const int screenW = GetSystemMetrics(SM_CXSCREEN);
	const int screenH = GetSystemMetrics(SM_CYSCREEN);

	WNDCLASSW wc{};
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInst;
	wc.lpszClassName = L"OvClass";

	if (!RegisterClassW(&wc))
	{
		Fatal(L"RegisterClassW failed.");
		return 1;
	}

	g_hwnd = CreateWindowExW(
		WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT |
		WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
		wc.lpszClassName, L"Ov",
		WS_POPUP | WS_VISIBLE,
		(screenW - WINDOW_W) / 2, (screenH - WINDOW_H) / 2,
		WINDOW_W, WINDOW_H,
		nullptr, nullptr, hInst, nullptr);

	if (!g_hwnd)
	{
		Fatal(L"CreateWindowExW failed.");
		return 1;
	}

	if (!RegisterHotKey(nullptr, 1, MOD_NOREPEAT, VK_F9))
	{
		Fatal(L"RegisterHotKey failed.");
		return 1;
	}

	HWINEVENTHOOK hook = SetWinEventHook(
		EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
		nullptr, WinEventProc, 0, 0,
		WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

	int exitCode = 1;

	D3D12Ctx ctx{};
	ComPtr<IDXGIFactory4> factory;

	if (!InitD3D12Ctx(ctx, factory))
		goto done;

	{
		SwapResources swapRes{};

		if (!InitSwapResources(
			swapRes, ctx, factory.Get(),
			static_cast<UINT>(g_winW),
			static_cast<UINT>(g_winH)))
		{
			goto done;
		}

		ComPtr<IDCompositionDevice> dcomp;

		if (FAILED(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&dcomp))))
		{
			Fatal(L"DCompositionCreateDevice failed.");
			goto done;
		}

		ComPtr<IDCompositionTarget> dcompTarget;

		if (FAILED(dcomp->CreateTargetForHwnd(g_hwnd, TRUE, &dcompTarget)))
		{
			Fatal(L"CreateTargetForHwnd failed.");
			goto done;
		}

		ComPtr<IDCompositionVisual> dcompVisual;

		if (FAILED(dcomp->CreateVisual(&dcompVisual)))
		{
			Fatal(L"CreateVisual failed.");
			goto done;
		}

		if (FAILED(dcompVisual->SetContent(swapRes.chain.Get())) ||
			FAILED(dcompTarget->SetRoot(dcompVisual.Get())) ||
			FAILED(dcomp->Commit()))
		{
			Fatal(L"DirectComposition setup failed.");
			goto done;
		}

		factory.Reset();

		MsaaResources msaa{};

		if (!InitMsaaResources(msaa, ctx, swapRes, MSAA_SAMPLES))
			goto done;

		RenderResources rr{};

		if (!InitRenderResources(rr, ctx, msaa))
			goto done;

		PrimeAllFrames(rr, swapRes, msaa, ctx);

		exitCode = 0;

		MSG msg{};

		for (;;)
		{
			while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
			{
				if (msg.message == WM_QUIT)
				{
					exitCode = static_cast<int>(msg.wParam);
					goto done;
				}

				if (msg.message == WM_HOTKEY && msg.wParam == 1)
				{
					PostQuitMessage(0);
					continue;
				}

				TranslateMessage(&msg);
				DispatchMessageW(&msg);
			}

			if (g_needResize)
			{
				g_needResize = false;
				ctx.WaitIdle();

				g_winW = static_cast<float>(g_newWidth);
				g_winH = static_cast<float>(g_newHeight);

				if (!ResizeSwap(swapRes, ctx, g_newWidth, g_newHeight))
					goto done;

				if (!InitMsaaResources(msaa, ctx, swapRes, MSAA_SAMPLES))
					goto done;

				for (UINT i = 0; i < BUF_CNT; ++i)
					rr.frameFenceValues[i] = 0;

				if (!RebuildVertexBuffer(rr, ctx))
					goto done;

				PrimeAllFrames(rr, swapRes, msaa, ctx);
			}

			WaitMessage();
		}
	}

done:
	UnregisterHotKey(nullptr, 1);
	UnhookWinEvent(hook);
	ctx.WaitIdle();
	return exitCode;
}