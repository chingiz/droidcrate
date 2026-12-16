class Droidcrate < Formula
  desc "Run Android apps on Apple Silicon Macs without the emulator"
  homepage "https://github.com/chingiz/droidcrate"
  url "https://github.com/chingiz/droidcrate.git",
      tag:      "v0.1.1",
      revision: "6736f4e68c4d1c007e30100993c31d24ef038339"
  head "https://github.com/chingiz/droidcrate.git", branch: "main"

  depends_on arch: :arm64
  depends_on :macos
  depends_on "lima"
  depends_on "scrcpy"

  def install
    libexec.install "droidcrate", "lima", "testing"
    bin.install_symlink libexec/"droidcrate"
  end

  def caveats
    <<~EOS
      droidcrate also needs adb and the Android CLI (droidsim), which ship as casks:
        brew install --cask android-platform-tools android-cli android-ndk

      Then check the setup and create the VM for the box backend (a few minutes, once):
        droidcrate doctor
        droidcrate up
    EOS
  end

  test do
    assert_equal version.to_s, shell_output("#{bin}/droidcrate --version").strip
  end
end
