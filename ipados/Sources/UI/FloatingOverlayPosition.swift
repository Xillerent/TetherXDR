import Foundation

/// Relative position inside the safe area, accounting for the overlay's size.
struct FloatingOverlayPosition {
    static let topLeft = Self(x: 0, y: 0)
    static let topRight = Self(x: 1, y: 0)

    var x: CGFloat
    var y: CGFloat

    static func load(_ key: String, fallback: Self) -> Self {
        guard let coordinates = UserDefaults.standard.array(forKey: "TetherXDR.\(key)") as? [Double],
              coordinates.count == 2, coordinates.allSatisfy({ $0.isFinite }) else { return fallback }
        return Self(x: fraction(CGFloat(coordinates[0])), y: fraction(CGFloat(coordinates[1])))
    }

    func save(_ key: String) {
        UserDefaults.standard.set([Double(x), Double(y)], forKey: "TetherXDR.\(key)")
    }

    func frame(size: CGSize, in area: CGRect) -> CGRect {
        let travel = availableTravel(size: size, in: area)
        return CGRect(x: area.minX + x * travel.width, y: area.minY + y * travel.height,
                      width: size.width, height: size.height)
    }

    func moved(by offset: CGPoint, size: CGSize, in area: CGRect) -> Self {
        let travel = availableTravel(size: size, in: area)
        return Self(x: travel.width > 0 ? Self.fraction(x + offset.x / travel.width) : x,
                    y: travel.height > 0 ? Self.fraction(y + offset.y / travel.height) : y)
    }

    private func availableTravel(size: CGSize, in area: CGRect) -> CGSize {
        CGSize(width: max(0, area.width - size.width), height: max(0, area.height - size.height))
    }

    private static func fraction(_ value: CGFloat) -> CGFloat {
        min(max(value, 0), 1)
    }
}
