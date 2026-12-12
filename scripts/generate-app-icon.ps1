# Generates the shared, high-DPI Windows application icon from vector GDI+ drawing.
# CMake invokes this before the Win32 resource compiler compiles app.rc.
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

$source = @"
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;
using System.Collections.Generic;

public static class Vac3IconGenerator
{
    private static GraphicsPath Rounded(RectangleF r, float radius)
    {
        var p = new GraphicsPath();
        float d = radius * 2.0f;
        p.AddArc(r.X, r.Y, d, d, 180, 90);
        p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
        p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
        p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
        p.CloseFigure();
        return p;
    }

    private static byte[] MakePng(int size)
    {
        using (var bmp = new Bitmap(size, size, PixelFormat.Format32bppArgb))
        using (var g = Graphics.FromImage(bmp))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.CompositingQuality = CompositingQuality.HighQuality;
            g.Clear(Color.Transparent);
            float u = size / 256.0f;
            var box = new RectangleF(18*u, 16*u, 220*u, 220*u);
            using (var shadow = Rounded(new RectangleF(box.X+1.5f*u, box.Y+3*u, box.Width, box.Height), 56*u))
            using (var shadowBrush = new SolidBrush(Color.FromArgb(22, 69, 89, 145)))
                g.FillPath(shadowBrush, shadow);
            using (var path = Rounded(box, 56*u))
            using (var bg = new LinearGradientBrush(box, Color.FromArgb(252,253,255),
                                                     Color.FromArgb(224,233,255), 90f))
            using (var edge = new Pen(Color.FromArgb(245,255,255,255), 1.5f*u))
            {
                g.FillPath(bg, path);
                g.DrawPath(edge, path);
            }
            float[] heights = { 40, 64, 92, 64, 40 };
            float center = size * 0.5f;
            float barWidth = 19.5f * u;
            float[] offsets = { -53, -26.5f, 0, 26.5f, 53 };
            for (int i=0; i<5; ++i)
            {
                float h = heights[i] * u;
                float x = center + offsets[i]*u - barWidth*0.5f;
                var bar = new RectangleF(x, center-h*0.5f, barWidth, h);
                using (var barPath = Rounded(bar, barWidth*0.5f))
                using (var brush = new LinearGradientBrush(bar, Color.FromArgb(39,166,255),
                                                           Color.FromArgb(70,55,232), 90f))
                    g.FillPath(brush, barPath);
            }
            using (var ms = new MemoryStream())
            {
                bmp.Save(ms, ImageFormat.Png);
                return ms.ToArray();
            }
        }
    }

    public static void WriteIcon(string path)
    {
        int[] sizes = { 16, 24, 32, 48, 64, 256 };
        var images = new List<byte[]>();
        foreach (int size in sizes) images.Add(MakePng(size));
        int offset = 6 + 16*sizes.Length;
        using (var output = new MemoryStream())
        using (var writer = new BinaryWriter(output))
        {
            writer.Write((ushort)0); writer.Write((ushort)1); writer.Write((ushort)sizes.Length);
            for (int i=0; i<sizes.Length; ++i)
            {
                int n = sizes[i];
                writer.Write((byte)(n==256?0:n));
                writer.Write((byte)(n==256?0:n));
                writer.Write((byte)0); writer.Write((byte)0);
                writer.Write((ushort)1); writer.Write((ushort)32);
                writer.Write((uint)images[i].Length);
                writer.Write((uint)offset);
                offset += images[i].Length;
            }
            foreach (byte[] image in images) writer.Write(image);
            File.WriteAllBytes(path, output.ToArray());
        }
    }
}
"@
$drawingAssemblies = @(
    [System.Drawing.Bitmap].Assembly.Location,
    [System.Drawing.RectangleF].Assembly.Location
) | Select-Object -Unique
Add-Type -TypeDefinition $source -ReferencedAssemblies $drawingAssemblies
$root = Split-Path -Parent $PSScriptRoot
[Vac3IconGenerator]::WriteIcon((Join-Path $root "engine\src\app.ico"))
[Vac3IconGenerator]::WriteIcon((Join-Path $root "installer\app.ico"))
Write-Host "Generated shared 16/24/32/48/64/256 px application icons."
