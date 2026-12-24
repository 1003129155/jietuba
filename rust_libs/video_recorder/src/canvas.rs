//! 录制画面全程留在显存：选区画布、叠加指针、转成编码器要的 NV12。

use std::{ptr, slice, thread};

use windows::{
    core::{s, Interface, BOOL, PCSTR},
    Win32::Graphics::{
        Direct3D::{Fxc::D3DCompile, ID3DBlob, ID3DInclude, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D_SRV_DIMENSION_TEXTURE2D},
        Direct3D10::ID3D10Multithread,
        Direct3D11::*,
        Dxgi::Common::{DXGI_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_NV12,
            DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8_UNORM, DXGI_SAMPLE_DESC},
    },
};

use crate::{capture::bgra_to_nv12, cursor::CursorImage, error::{Failure, Result}};

/// ps_luma 和 ps_chroma 必须与 capture::bgra_to_nv12 逐值一致，ps_colour 与 capture::nv12_to_bgra 一致，
/// 经显存和经内存得到的颜色才相同。
const SHADERS: &str = r"
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Vertex vs_main(uint id : SV_VertexID) {
    Vertex output;
    output.uv = float2((id << 1) & 2, id & 2);
    output.position = float4(output.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}

Texture2D<float4> first : register(t0);
Texture2D<float4> second : register(t1);

int3 rgb(int2 at) { return int3(round(first.Load(int3(at, 0)).rgb * 255.0)); }

float4 ps_luma(Vertex input) : SV_Target {
    int3 c = rgb(int2(input.position.xy));
    return (((66 * c.r + 129 * c.g + 25 * c.b + 128) >> 8) + 16) / 255.0;
}

float4 ps_chroma(Vertex input) : SV_Target {
    int2 origin = int2(input.position.xy) * 2;
    int2 sum = 0;
    [unroll] for (int i = 0; i < 4; ++i) {
        int3 c = rgb(origin + int2(i & 1, i >> 1));
        sum += int2((-38 * c.r - 74 * c.g + 112 * c.b + 128) >> 8,
                    (112 * c.r - 94 * c.g - 18 * c.b + 128) >> 8) + 128;
    }
    return float4(((sum + 2) >> 2) / 255.0, 0, 0);
}

float4 ps_colour(Vertex input) : SV_Target {
    int2 at = int2(input.position.xy);
    int y = 298 * (int(round(first.Load(int3(at, 0)).r * 255.0)) - 16) + 128;
    int2 c = int2(round(second.Load(int3(at / 2, 0)).rg * 255.0)) - 128;
    int3 colour = int3(y + 409 * c.y, y - 100 * c.x - 208 * c.y, y + 516 * c.x) >> 8;
    return float4(clamp(colour, 0, 255) / 255.0, 1);
}

struct Blend { float4 on_black : SV_Target0; float4 on_white : SV_Target1; };
Blend ps_cursor(Vertex input) {
    uint width, height;
    first.GetDimensions(width, height);
    int3 at = int3(input.uv * float2(width, height), 0);
    Blend output;
    output.on_black = first.Load(at);
    output.on_white = second.Load(at);
    return output;
}
";

fn check<T>(result: windows::core::Result<T>, operation: &str) -> Result<T> {
    result.map_err(|error| Failure::new("encoding", format!("{operation}: 0x{:08x}", error.code().0 as u32)))
}

fn created<T>(object: Option<T>, operation: &str) -> Result<T> {
    object.ok_or_else(|| Failure::new("encoding", format!("{operation} returned nothing")))
}

/// 编码器在自己的线程上用同一个设备；一组状态设置加绘制要整体占住上下文。
struct ContextLock<'a>(&'a ID3D10Multithread);
impl<'a> ContextLock<'a> {
    fn new(lock: &'a ID3D10Multithread) -> Self { unsafe { lock.Enter(); } Self(lock) }
}
impl Drop for ContextLock<'_> { fn drop(&mut self) { unsafe { self.0.Leave(); } } }

pub struct Canvas {
    device: ID3D11Device,
    context: ID3D11DeviceContext,
    lock: ID3D10Multithread,
    width: u32,
    height: u32,
    texture: ID3D11Texture2D,
    target: ID3D11RenderTargetView,
    source: ID3D11ShaderResourceView,
    vertex: ID3D11VertexShader,
    luma: ID3D11PixelShader,
    chroma: ID3D11PixelShader,
    cursor: ID3D11PixelShader,
    cursor_blend: ID3D11BlendState,
    shape: Option<(CursorImage, Picture)>,
}

/// 已经放进显存、可以反复画的图案。
pub struct Picture {
    width: u32,
    height: u32,
    views: [Option<ID3D11ShaderResourceView>; 2],
}

/// 解码出的 NV12 画面在这里中转，再转成画布的颜色。
pub struct Decoded {
    texture: ID3D11Texture2D,
    views: [Option<ID3D11ShaderResourceView>; 2],
    colour: ID3D11PixelShader,
}

impl Canvas {
    /// 设备必须是录制要用的那一个；驱动转出的颜色不对时返回错误，由调用方改走内存路径。
    pub fn new(device: &ID3D11Device, context: &ID3D11DeviceContext, width: u32, height: u32) -> Result<Self> {
        let canvas = Self::create(device, context, width, height)?;
        Self::create(device, context, 16, 16)?.verify_conversion()?;
        Ok(canvas)
    }

    fn create(device: &ID3D11Device, context: &ID3D11DeviceContext, width: u32, height: u32) -> Result<Self> {
        unsafe {
            let lock = check(context.cast::<ID3D10Multithread>(), "D3D11 multithread protection")?;
            let _ = lock.SetMultithreadProtected(true);
            let texture = create_texture(device, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT,
                D3D11_BIND_RENDER_TARGET.0 | D3D11_BIND_SHADER_RESOURCE.0, 0, None)?;
            let mut target = None;
            check(device.CreateRenderTargetView(&texture, None, Some(&mut target)), "Canvas target")?;
            let mut source = None;
            check(device.CreateShaderResourceView(&texture, None, Some(&mut source)), "Canvas view")?;
            let mut vertex = None;
            check(device.CreateVertexShader(&compile(s!("vs_main"), s!("vs_4_0"))?, None, Some(&mut vertex)), "Vertex shader")?;
            let pixel = |entry| -> Result<ID3D11PixelShader> {
                let mut shader = None;
                check(device.CreatePixelShader(&compile(entry, s!("ps_4_0"))?, None, Some(&mut shader)), "Pixel shader")?;
                created(shader, "Pixel shader")
            };
            // 结果 = 画在黑底上的指针 ×(1 - 底色) + 画在白底上的指针 × 底色：
            // 不透明、半透明和反色像素都由这一条公式得出。
            let mut blend = D3D11_BLEND_DESC::default();
            blend.RenderTarget[0] = D3D11_RENDER_TARGET_BLEND_DESC {
                BlendEnable: true.into(),
                SrcBlend: D3D11_BLEND_INV_DEST_COLOR, DestBlend: D3D11_BLEND_SRC1_COLOR, BlendOp: D3D11_BLEND_OP_ADD,
                SrcBlendAlpha: D3D11_BLEND_ZERO, DestBlendAlpha: D3D11_BLEND_ONE, BlendOpAlpha: D3D11_BLEND_OP_ADD,
                RenderTargetWriteMask: D3D11_COLOR_WRITE_ENABLE_ALL.0 as u8,
            };
            let mut cursor_blend = None;
            check(device.CreateBlendState(&blend, Some(&mut cursor_blend)), "Cursor blending")?;
            Ok(Self {
                device: device.clone(), context: context.clone(), lock, width, height, texture,
                target: created(target, "Canvas target")?, source: created(source, "Canvas view")?,
                vertex: created(vertex, "Vertex shader")?,
                luma: pixel(s!("ps_luma"))?, chroma: pixel(s!("ps_chroma"))?, cursor: pixel(s!("ps_cursor"))?,
                cursor_blend: created(cursor_blend, "Cursor blending")?, shape: None,
            })
        }
    }

    pub fn device(&self) -> &ID3D11Device { &self.device }

    /// 复制 `texture` 中以 (x, y) 为左上角的画布大小区域；两者必须属于同一设备。
    pub fn copy_from(&self, texture: &ID3D11Texture2D, x: u32, y: u32) {
        let area = D3D11_BOX { left: x, top: y, front: 0, right: x + self.width, bottom: y + self.height, back: 1 };
        unsafe { self.context.CopySubresourceRegion(&self.texture, 0, 0, 0, 0, texture, 0, Some(&area)); }
    }

    pub fn upload(&self, bgra: &[u8]) -> Result<()> {
        if bgra.len() != self.width as usize * self.height as usize * 4 {
            return Err(Failure::new("capture", "Captured frame does not match the canvas"));
        }
        unsafe { self.context.UpdateSubresource(&self.texture, 0, None, bgra.as_ptr().cast(), self.width * 4, 0); }
        Ok(())
    }

    /// 指针图案的左上角落在画布的 (x, y)，超出画布的部分由视口裁掉。
    pub fn draw_cursor(&mut self, image: CursorImage, x: i32, y: i32) -> Result<()> {
        if self.shape.as_ref().is_none_or(|(current, _)| *current != image) {
            let picture = self.picture(&image)?;
            self.shape = Some((image, picture));
        }
        if let Some((_, picture)) = &self.shape { self.draw_picture(picture, x, y); }
        Ok(())
    }

    pub fn picture(&self, image: &CursorImage) -> Result<Picture> {
        let (width, height) = (image.width, image.height);
        let view = |pixels: &[u8]| -> Result<Option<ID3D11ShaderResourceView>> {
            let texture = create_texture(&self.device, width, height, DXGI_FORMAT_B8G8R8A8_UNORM,
                D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE.0, 0, Some((pixels, width * 4)))?;
            let mut view = None;
            check(unsafe { self.device.CreateShaderResourceView(&texture, None, Some(&mut view)) }, "Cursor view")?;
            Ok(view)
        };
        Ok(Picture { width, height, views: [view(&image.on_black)?, view(&image.on_white)?] })
    }

    /// 与 `draw_cursor` 同一套坐标和混合方式。
    pub fn draw_picture(&self, picture: &Picture, x: i32, y: i32) {
        let _lock = ContextLock::new(&self.lock);
        self.draw(&self.target, (x as f32, y as f32, picture.width as f32, picture.height as f32), &self.cursor,
            &picture.views, Some(&self.cursor_blend));
    }

    pub fn decoded(&self) -> Result<Decoded> {
        let texture = create_texture(&self.device, self.width, self.height, DXGI_FORMAT_NV12, D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE.0, 0, None)?;
        let view = |format: DXGI_FORMAT| -> Result<Option<ID3D11ShaderResourceView>> {
            let desc = D3D11_SHADER_RESOURCE_VIEW_DESC {
                Format: format, ViewDimension: D3D_SRV_DIMENSION_TEXTURE2D,
                Anonymous: D3D11_SHADER_RESOURCE_VIEW_DESC_0 { Texture2D: D3D11_TEX2D_SRV { MostDetailedMip: 0, MipLevels: 1 } },
            };
            let mut view = None;
            check(unsafe { self.device.CreateShaderResourceView(&texture, Some(&desc), Some(&mut view)) }, "Decoded plane")?;
            Ok(view)
        };
        let views = [view(DXGI_FORMAT_R8_UNORM)?, view(DXGI_FORMAT_R8G8_UNORM)?];
        let mut colour = None;
        check(unsafe { self.device.CreatePixelShader(&compile(s!("ps_colour"), s!("ps_4_0"))?, None, Some(&mut colour)) }, "Colour shader")?;
        Ok(Decoded { texture, views, colour: created(colour, "Colour shader")? })
    }

    /// 把 `texture` 第 `slice` 层左上角的画面放到画布上；返回后 `texture` 就可以还给解码器。
    pub fn show_decoded(&self, decoded: &Decoded, texture: &ID3D11Texture2D, slice: u32) -> Result<()> {
        let area = D3D11_BOX { left: 0, top: 0, front: 0, right: self.width, bottom: self.height, back: 1 };
        unsafe { self.context.CopySubresourceRegion(&decoded.texture, 0, 0, 0, 0, texture, slice, Some(&area)); }
        // 解码器不等排队中的复制，画面一还回去就会写入后面的内容。
        self.finish()?;
        let _lock = ContextLock::new(&self.lock);
        self.draw(&self.target, (0.0, 0.0, self.width as f32, self.height as f32), &decoded.colour, &decoded.views, None);
        Ok(())
    }

    /// 等显卡做完已经提交给它的工作。
    fn finish(&self) -> Result<()> {
        let mut query = None;
        let desc = D3D11_QUERY_DESC { Query: D3D11_QUERY_EVENT, MiscFlags: 0 };
        check(unsafe { self.device.CreateQuery(&desc, Some(&mut query)) }, "Completion query")?;
        let query = created(query, "Completion query")?;
        unsafe { self.context.End(&query); }
        loop {
            // 没做完时返回 S_FALSE，包装后的函数分不出来，看写回的标记。
            let mut done = BOOL(0);
            check(unsafe { self.context.GetData(&query, Some(ptr::from_mut(&mut done).cast()), size_of::<BOOL>() as u32, 0) }, "Completion query")?;
            if done.as_bool() { return Ok(()); }
            thread::yield_now();
        }
    }

    /// 把画布转成 NV12，写入 `output` 的第 `slice` 层。
    pub fn convert_to(&self, output: &ID3D11Texture2D, slice: u32) -> Result<()> {
        let plane = |format: DXGI_FORMAT| -> Result<ID3D11RenderTargetView> {
            let desc = D3D11_RENDER_TARGET_VIEW_DESC {
                Format: format, ViewDimension: D3D11_RTV_DIMENSION_TEXTURE2DARRAY,
                Anonymous: D3D11_RENDER_TARGET_VIEW_DESC_0 {
                    Texture2DArray: D3D11_TEX2D_ARRAY_RTV { MipSlice: 0, FirstArraySlice: slice, ArraySize: 1 },
                },
            };
            let mut view = None;
            check(unsafe { self.device.CreateRenderTargetView(output, Some(&desc), Some(&mut view)) }, "NV12 plane")?;
            created(view, "NV12 plane")
        };
        let (luma, chroma) = (plane(DXGI_FORMAT_R8_UNORM)?, plane(DXGI_FORMAT_R8G8_UNORM)?);
        let (width, height) = (self.width as f32, self.height as f32);
        let source = [Some(self.source.clone()), None];
        let _lock = ContextLock::new(&self.lock);
        self.draw(&luma, (0.0, 0.0, width, height), &self.luma, &source, None);
        self.draw(&chroma, (0.0, 0.0, width / 2.0, height / 2.0), &self.chroma, &source, None);
        Ok(())
    }

    fn draw(&self, target: &ID3D11RenderTargetView, (x, y, width, height): (f32, f32, f32, f32),
        shader: &ID3D11PixelShader, sources: &[Option<ID3D11ShaderResourceView>; 2], blend: Option<&ID3D11BlendState>)
    {
        let viewport = D3D11_VIEWPORT { TopLeftX: x, TopLeftY: y, Width: width, Height: height, MinDepth: 0.0, MaxDepth: 1.0 };
        unsafe {
            self.context.OMSetRenderTargets(Some(&[Some(target.clone())]), None::<&ID3D11DepthStencilView>);
            self.context.OMSetBlendState(blend, None, u32::MAX);
            self.context.RSSetViewports(Some(&[viewport]));
            self.context.IASetInputLayout(None::<&ID3D11InputLayout>);
            self.context.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            self.context.VSSetShader(&self.vertex, None);
            self.context.PSSetShader(shader, None);
            self.context.PSSetShaderResources(0, Some(sources));
            self.context.Draw(3, 0);
            // 画布接着要当目标、混合状态不能带进抓屏库的绘制，都在这里还原。
            self.context.PSSetShaderResources(0, Some(&[None, None]));
            self.context.OMSetBlendState(None, None, u32::MAX);
            self.context.OMSetRenderTargets(None, None::<&ID3D11DepthStencilView>);
        }
    }

    /// 部分驱动能创建 NV12 目标却写错色度；录完才发现就晚了，开始前拿小图和 CPU 结果比一次。
    fn verify_conversion(&self) -> Result<()> {
        let pixels = self.width * self.height;
        let bgra: Vec<u8> = (0..pixels).flat_map(|at| {
            let (x, y) = (at % self.width, at / self.width);
            [(x * 16) as u8, (y * 16) as u8, (255 - x * 8 - y * 8) as u8, 255]
        }).collect();
        self.upload(&bgra)?;
        let mut expected = vec![0; pixels as usize * 3 / 2];
        bgra_to_nv12(&bgra, &mut expected, self.width, self.height)?;
        let converted = self.read_nv12()?;
        if converted.iter().zip(&expected).all(|(got, want)| got.abs_diff(*want) <= 1) { return Ok(()); }
        Err(Failure::new("encoding", "The graphics driver converts colours incorrectly"))
    }

    fn read_nv12(&self) -> Result<Vec<u8>> {
        let output = create_texture(&self.device, self.width, self.height, DXGI_FORMAT_NV12, D3D11_USAGE_DEFAULT,
            D3D11_BIND_RENDER_TARGET.0, 0, None)?;
        self.convert_to(&output, 0)?;
        self.read(&output, DXGI_FORMAT_NV12, self.height as usize * 3 / 2, self.width as usize)
    }

    fn read(&self, texture: &ID3D11Texture2D, format: DXGI_FORMAT, rows: usize, row_bytes: usize) -> Result<Vec<u8>> {
        let staging = create_texture(&self.device, self.width, self.height, format, D3D11_USAGE_STAGING, 0,
            D3D11_CPU_ACCESS_READ.0, None)?;
        let mut bytes = Vec::with_capacity(rows * row_bytes);
        unsafe {
            self.context.CopyResource(&staging, texture);
            let mut mapped = D3D11_MAPPED_SUBRESOURCE::default();
            check(self.context.Map(&staging, 0, D3D11_MAP_READ, 0, Some(&mut mapped)), "Read back a frame")?;
            for row in 0..rows {
                bytes.extend_from_slice(slice::from_raw_parts(
                    mapped.pData.cast::<u8>().add(row * mapped.RowPitch as usize), row_bytes));
            }
            self.context.Unmap(&staging, 0);
        }
        Ok(bytes)
    }
}

#[allow(clippy::too_many_arguments)]
fn create_texture(device: &ID3D11Device, width: u32, height: u32, format: DXGI_FORMAT, usage: D3D11_USAGE,
    bind: i32, cpu_access: i32, pixels: Option<(&[u8], u32)>) -> Result<ID3D11Texture2D>
{
    let desc = D3D11_TEXTURE2D_DESC {
        Width: width, Height: height, MipLevels: 1, ArraySize: 1, Format: format,
        SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 }, Usage: usage,
        BindFlags: bind as u32, CPUAccessFlags: cpu_access as u32, MiscFlags: 0,
    };
    let data = pixels.map(|(pixels, pitch)| D3D11_SUBRESOURCE_DATA {
        pSysMem: pixels.as_ptr().cast(), SysMemPitch: pitch, SysMemSlicePitch: 0 });
    let mut texture = None;
    check(unsafe { device.CreateTexture2D(&desc, data.as_ref().map(std::ptr::from_ref), Some(&mut texture)) }, "Create texture")?;
    created(texture, "Create texture")
}

fn compile(entry: PCSTR, target: PCSTR) -> Result<Vec<u8>> {
    let mut code: Option<ID3DBlob> = None;
    let bytes = unsafe {
        check(D3DCompile(SHADERS.as_ptr().cast(), SHADERS.len(), None, None, None::<&ID3DInclude>,
            entry, target, 0, 0, &mut code, None), "Compile shader")?;
        let code = created(code, "Compile shader")?;
        slice::from_raw_parts(code.GetBufferPointer().cast::<u8>(), code.GetBufferSize()).to_vec()
    };
    Ok(bytes)
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use crate::{capture::nv12_to_bgra, export::copy_nv12, writer::create_device};

    /// 系统自带的软件光栅化器，任何机器上都有。
    fn software_device() -> (ID3D11Device, ID3D11DeviceContext) {
        use windows::Win32::{Foundation::HMODULE, Graphics::Direct3D::D3D_DRIVER_TYPE_WARP};
        let (mut device, mut context) = (None, None);
        unsafe { D3D11CreateDevice(None, D3D_DRIVER_TYPE_WARP, HMODULE::default(), D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            None, D3D11_SDK_VERSION, Some(&mut device), None, Some(&mut context)) }.unwrap();
        (device.unwrap(), context.unwrap())
    }

    pub(crate) fn canvas(width: u32, height: u32) -> Canvas {
        let (device, context) = create_device().unwrap_or_else(|_| software_device());
        Canvas::new(&device, &context, width, height).unwrap()
    }

    /// 每个像素颜色都不同的底图，覆盖三个通道的全部取值。
    fn colours(width: u32, height: u32) -> Vec<u8> {
        (0..width * height).flat_map(|at| {
            let mixed = at.wrapping_mul(2_654_435_761);
            [at as u8, (mixed >> 8) as u8, (mixed >> 16) as u8, 255]
        }).collect()
    }

    fn read_canvas(canvas: &Canvas) -> Vec<u8> {
        canvas.read(&canvas.texture, DXGI_FORMAT_B8G8R8A8_UNORM, canvas.height as usize, canvas.width as usize * 4).unwrap()
    }

    #[test]
    fn conversion_matches_the_memory_path_exactly() {
        for (width, height) in [(64, 48), (322, 182)] {
            let canvas = canvas(width, height);
            let bgra = colours(width, height);
            canvas.upload(&bgra).unwrap();
            let mut expected = vec![0; (width * height * 3 / 2) as usize];
            bgra_to_nv12(&bgra, &mut expected, width, height).unwrap();
            assert_eq!(canvas.read_nv12().unwrap(), expected);
        }
    }

    /// 换一套驱动实现也要得到同样的数值。
    #[test]
    fn conversion_matches_on_the_software_rasterizer() {
        let (device, context) = software_device();
        Canvas::new(&device, &context, 64, 48).unwrap();
    }

    #[test]
    fn decoded_pictures_match_the_memory_path_exactly() {
        let larger = canvas(336, 192);
        larger.upload(&colours(336, 192)).unwrap();
        // 解码器给的画面带补边，比录像大一圈。
        let frame = create_texture(&larger.device, 336, 192, DXGI_FORMAT_NV12, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET.0, 0, None).unwrap();
        larger.convert_to(&frame, 0).unwrap();
        let canvas = Canvas::new(&larger.device, &larger.context, 322, 182).unwrap();
        canvas.show_decoded(&canvas.decoded().unwrap(), &frame, 0).unwrap();
        let (padded, mut frame, mut expected) = (larger.read_nv12().unwrap(), vec![0; 322 * 182 * 3 / 2], vec![0; 322 * 182 * 4]);
        copy_nv12(&padded, 336, 192, &mut frame, 322).unwrap();
        nv12_to_bgra(&frame, &mut expected, 322, 182).unwrap();
        assert_eq!(read_canvas(&canvas), expected);
    }

    #[test]
    fn copy_takes_the_requested_area() {
        let source = canvas(64, 48);
        let bgra = colours(64, 48);
        source.upload(&bgra).unwrap();
        let area = Canvas::new(&source.device, &source.context, 20, 10).unwrap();
        area.copy_from(&source.texture, 7, 5);
        let expected: Vec<u8> = (5..15).flat_map(|y| bgra[(y * 64 + 7) * 4..(y * 64 + 27) * 4].to_vec()).collect();
        assert_eq!(read_canvas(&area), expected);
    }

    #[test]
    fn cursor_pixels_cover_blend_or_invert_what_is_below() {
        let mut canvas = canvas(16, 16);
        let bgra = colours(16, 16);
        canvas.upload(&bgra).unwrap();
        // 依次为：不透明红、全透明、半透明白、反色。
        let image = CursorImage { width: 2, height: 2,
            on_black: [[0, 0, 255, 0], [0, 0, 0, 0], [128, 128, 128, 0], [255, 255, 255, 0]].concat(),
            on_white: [[0, 0, 255, 0], [255, 255, 255, 0], [255, 255, 255, 0], [0, 0, 0, 0]].concat() };
        // 左上角在画布外一格，只有右下的反色像素落在画布内。
        canvas.draw_cursor(image.clone(), -1, -1).unwrap();
        canvas.draw_cursor(image, 5, 6).unwrap();
        let drawn = read_canvas(&canvas);
        let mut expected = bgra;
        let at = |x: usize, y: usize| (y * 16 + x) * 4;
        for channel in 0..3 {
            expected[at(0, 0) + channel] = 255 - expected[at(0, 0) + channel];
            expected[at(5, 6) + channel] = [0, 0, 255][channel];
            let below = u32::from(expected[at(5, 7) + channel]);
            expected[at(5, 7) + channel] = (128 + (below * 127 + 127) / 255) as u8;
            expected[at(6, 7) + channel] = 255 - expected[at(6, 7) + channel];
        }
        for (index, (got, want)) in drawn.iter().zip(&expected).enumerate() {
            assert!(got.abs_diff(*want) <= 1, "byte {index}: {got} instead of {want}");
        }
    }
}
