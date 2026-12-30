use crate::settings::ColorAdjustments;

pub(crate) type ColorTransform = [f32; 12];
pub(crate) const IDENTITY: ColorTransform = [1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0.];

/// Fold the controls into a single affine RGB transform once per change.
/// The fourth column multiplies alpha, so the result stays premultiplied.
pub(crate) fn color_transform(settings: ColorAdjustments) -> ColorTransform {
    if !settings.enabled {
        return IDENTITY;
    }
    let c = settings.normalized();
    // Rotate about the neutral grey axis. At +120 degrees red becomes green.
    let (sin, cos) = ((c.hue % 360) as f32).to_radians().sin_cos();
    let base = (1.0 - cos) / 3.0;
    let skew = sin / 3.0_f32.sqrt();
    let rotation = [base + cos, base - skew, base + skew];
    let luma = [0.2126, 0.7152, 0.0722];
    let saturation = c.saturation as f32 / 100.0;
    let brightness = c.brightness as f32 / 100.0;
    let contrast = c.contrast as f32 / 100.0;
    let mut matrix = [0.0; 12];
    let (rows, _) = matrix.as_chunks_mut::<4>();
    for (i, row) in rows.iter_mut().enumerate() {
        let tint = ((c.tint_rgb >> (16 - 8 * i)) & 0xff) as f32 / 255.0;
        let gain = brightness * tint;
        // Desaturate towards luma, rotate hue, apply contrast around 50%
        // grey, then scale brightness and tint. Clamp only at the display.
        for j in 0..3 {
            let coefficient = saturation * rotation[(j + 3 - i) % 3] + (1.0 - saturation) * luma[j];
            row[j] = gain * contrast * coefficient;
        }
        row[3] = gain * (1.0 - contrast) * 0.5;
    }
    matrix
}

#[cfg(test)]
mod tests {
    use super::*;

    fn check(settings: ColorAdjustments, input: [f32; 4], expected: [f32; 3]) {
        let matrix = color_transform(ColorAdjustments {
            enabled: true,
            ..settings
        });
        let (rows, _) = matrix.as_chunks::<4>();
        for (row, expected) in rows.iter().zip(expected) {
            let value: f32 = row.iter().zip(input).map(|(a, b)| a * b).sum();
            assert!((value - expected).abs() < 0.00001, "{value} != {expected}");
        }
    }

    #[test]
    fn disabled_and_neutral_are_exact_identity() {
        let mut settings = ColorAdjustments {
            hue: 150,
            brightness: 0,
            ..Default::default()
        };
        assert_eq!(color_transform(settings), IDENTITY);
        settings = ColorAdjustments {
            enabled: true,
            ..Default::default()
        };
        assert_eq!(color_transform(settings), IDENTITY);
        settings.hue = 360;
        assert_eq!(color_transform(settings), IDENTITY);
    }

    #[test]
    fn each_control_and_combined_premultiplied_colors() {
        let neutral = ColorAdjustments::default();
        let red = [1., 0., 0., 1.];
        check(
            ColorAdjustments {
                hue: 120,
                ..neutral
            },
            red,
            [0., 1., 0.],
        );
        check(
            ColorAdjustments {
                saturation: 0,
                ..neutral
            },
            red,
            [0.2126; 3],
        );
        check(
            ColorAdjustments {
                brightness: 80,
                ..neutral
            },
            red,
            [0.8, 0., 0.],
        );
        check(
            ColorAdjustments {
                contrast: 0,
                ..neutral
            },
            red,
            [0.5; 3],
        );
        check(
            ColorAdjustments {
                tint_rgb: 0xff6600,
                ..neutral
            },
            [1.; 4],
            [1., 0.4, 0.],
        );
        let combined = ColorAdjustments {
            hue: 120,
            saturation: 100,
            contrast: 50,
            brightness: 50,
            tint_rgb: 0xff6600,
            ..neutral
        };
        check(combined, [0.5, 0., 0., 0.5], [0.0625, 0.075, 0.]);
        check(combined, [0.; 4], [0.; 3]);
    }
}
