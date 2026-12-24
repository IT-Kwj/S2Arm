// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import SwiftUI
import NXLauncher

/// Shared page margins and fixed footer for export setup, progress and results.
struct ExportPageLayout<Content: View, Actions: View>: View {
    let content: Content
    let actions: Actions

    init(@ViewBuilder content: () -> Content, @ViewBuilder actions: () -> Actions) {
        self.content = content(); self.actions = actions()
    }

    var body: some View {
        VStack(spacing: 0) {
            ScrollView(.vertical) {
                content
                    .padding(.horizontal, LauncherTheme.Metrics.libraryInset)
                    .padding(.top, 24).padding(.bottom, 48)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            Rectangle().fill(LauncherTheme.Colors.border).frame(height: 1)
            actions
                .padding(.horizontal, LauncherTheme.Metrics.libraryInset).padding(.vertical, 16)
                .frame(maxWidth: .infinity)
        }
    }
}
