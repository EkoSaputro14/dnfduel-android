// The harness as a native library (NativeAOT, -p:NativeLib=Shared): the Android app translates the player's shaders on
// the phone with it (games/p5r: the import). Same batch as the command line; the app reads the progress while it runs.
//   int spirv_harness_main(int argc, const char** argv)   the command line's arguments (no program name), 0 = done
//   void spirv_harness_progress(int* done, int* total)    blocks translated so far, and how many there are

using System;
using System.Runtime.InteropServices;
using System.Threading;

namespace SpirvHarness
{
    static unsafe class Exports
    {
        [UnmanagedCallersOnly(EntryPoint = "spirv_harness_main")]
        static int RunExport(int argc, byte** argv)
        {
            string[] args = new string[argc];
            for (int i = 0; i < argc; i++) args[i] = Marshal.PtrToStringUTF8((IntPtr)argv[i]);
            try
            {
                return Program.Run(args);
            }
            catch (Exception e)
            {
                Console.Error.WriteLine(e);
                return 3;
            }
        }

        [UnmanagedCallersOnly(EntryPoint = "spirv_harness_progress")]
        static void ProgressExport(int* done, int* total)
        {
            *done = Volatile.Read(ref Program.Done);
            *total = Volatile.Read(ref Program.Total);
        }

        [UnmanagedCallersOnly(EntryPoint = "spirv_harness_translate")]
        static int TranslateExport(byte* codePtr, int codeLen, byte* ctrlPtr, int ctrlLen,
                                   byte* outSpv, int maxSpv, int* outSpvLen,
                                   byte* outRes, int maxRes)
        {
            if (codePtr == null || ctrlPtr == null || codeLen <= 0 || ctrlLen <= 0) return 1;
            try
            {
                byte[] code = new ReadOnlySpan<byte>(codePtr, codeLen).ToArray();
                byte[] ctrl = new ReadOnlySpan<byte>(ctrlPtr, ctrlLen).ToArray();
                Result r = Program.Translate(code, ctrl, out byte[] spv, false);
                if (spv == null || spv.Length == 0) return 2;
                if (outSpvLen != null) *outSpvLen = spv.Length;
                if (outSpv == null || spv.Length > maxSpv) return -2;
                new ReadOnlySpan<byte>(spv).CopyTo(new Span<byte>(outSpv, maxSpv));
                if (outRes != null && maxRes > 0)
                {
                    byte[] resBytes = System.Text.Encoding.UTF8.GetBytes(r.Resources ?? "");
                    int copyLen = Math.Min(resBytes.Length, maxRes - 1);
                    new ReadOnlySpan<byte>(resBytes, 0, copyLen).CopyTo(new Span<byte>(outRes, maxRes));
                    outRes[copyLen] = 0;
                }
                return 0;
            }
            catch (Exception e)
            {
                Console.Error.WriteLine(e);
                return 3;
            }
        }
    }
}
