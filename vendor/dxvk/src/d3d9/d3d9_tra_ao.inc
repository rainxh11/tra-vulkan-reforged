  void D3D9DeviceEx::CaptureTraAoDepth() {
    static const bool enabled = [] {
      const auto view = env::getEnvVar("TRA_RT_VIEW");
      return view == "ao" || view == "lighting" || view == "pathtrace" ||
        (view != "albedo" && !env::getEnvVar("TRA_NATIVE_AO").empty());
    }();
    if (!enabled || m_traAoFrame.depth || !m_state.depthStencil || !m_state.vertexShader ||
        !m_implicitSwapchain || !m_state.renderStates[D3DRS_ZENABLE] ||
        GetCommonShader(m_state.vertexShader)->GetTraWorldVariant() != 1)
      return;

    const auto& depth = m_state.depthStencil->GetCommonTexture()->GetImage();
    const auto& color = m_implicitSwapchain->GetBackBuffer(0)->GetCommonTexture()->GetImage();
    const auto& vp = m_state.viewport;
    if (depth->info().extent != color->info().extent || depth->info().sampleCount != VK_SAMPLE_COUNT_1_BIT ||
        vp.X || vp.Y || vp.Width != depth->info().extent.width || vp.Height != depth->info().extent.height)
      return;

    // The known world shader uses c0-c3 as rows of its perspective transform.
    // The normalized c3 axis gives view depth, and c2 is affine in that depth.
    const auto* c = m_state.vsConsts->fConsts;
    const auto xyzDot = [](const Vector4& a, const Vector4& b) {
      return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
    };
    const float w2 = xyzDot(c[3], c[3]);
    if (!(w2 > 0.000001f))
      return;
    const float scaleX = std::sqrt(xyzDot(c[0], c[0]) / w2);
    const float scaleY = std::sqrt(xyzDot(c[1], c[1]) / w2);
    const float slope = xyzDot(c[2], c[3]) / w2;
    const float intercept = c[2][3] - slope * c[3][3];
    const float nearDepth = std::clamp(vp.MinZ, 0.0f, 1.0f);
    const float depthBias = vp.MinZ < 0.5f ? 0.001f : 0.0f;
    const float range = std::clamp(std::max(vp.MaxZ, vp.MinZ + depthBias), 0.0f, 1.0f) - nearDepth;
    if (!(scaleX > 0.05f && scaleY > 0.05f && slope >= 1.0f && intercept < -0.000001f && range > 0.01f))
      return;
    m_traAoFrame = {depth, {scaleX, scaleY, slope, intercept, nearDepth, range}};
  }
