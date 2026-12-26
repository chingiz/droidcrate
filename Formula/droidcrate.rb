class Droidcrate < Formula
  desc "Run Android apps on Apple Silicon Macs without a VM or the emulator"
  homepage "https://github.com/chingiz/droidcrate"
  url "https://github.com/chingiz/droidcrate.git",
      tag:      "v0.3.1",
      revision: "cdeb33f3d6904595c1a9aee0a9e7147649d59c63"
  license "Apache-2.0"
  head "https://github.com/chingiz/droidcrate.git", branch: "main"

  depends_on arch: :arm64
  depends_on :macos

  def install
    libexec.install "droidcrate", "testing"
    bin.install_symlink libexec/"droidcrate"
  end

  def caveats
    <<~EOS
      droidcrate also needs adb and the Android CLI (droidsim), which ship as casks:
        brew install --cask android-platform-tools android-cli

      Then check the setup and start native Android (the first time: a 694 MB download):
        droidcrate doctor
        droidcrate up
    EOS
  end

  test do
    assert_equal version.to_s, shell_output("#{bin}/droidcrate --version").strip
  end
end
