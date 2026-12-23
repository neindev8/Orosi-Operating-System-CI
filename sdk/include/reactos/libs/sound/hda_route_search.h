/*
 * PROJECT:     Orosi HD Audio driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Allocation-free HDA capture-route graph walk
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * HDA node ids fit in one byte, so the visited set is a fixed 256-bit bitmap.
 */
#pragma once

typedef BOOLEAN (NTAPI *PHDA_ROUTE_DESCRIBE_NODE)(
    PVOID Context,
    ULONG NodeId,
    PUCHAR NodeType,
    PULONG ConnectionCount,
    const USHORT **Connections);

typedef BOOLEAN (NTAPI *PHDA_ROUTE_IS_TARGET_PIN)(
    PVOID Context,
    ULONG NodeId);

static __inline BOOLEAN
HdaRouteReachesPinInternal(
    PVOID Context,
    PHDA_ROUTE_DESCRIBE_NODE DescribeNode,
    PHDA_ROUTE_IS_TARGET_PIN IsTargetPin,
    ULONG NodeId,
    ULONG Depth,
    PULONG Visited,
    PULONG VisitCount)
{
    const USHORT *Connections;
    ULONG ConnectionCount, Index, Mask;
    UCHAR NodeType;

    if (NodeId >= 256)
        return FALSE;

    Mask = 1u << (NodeId & 31);
    if (Visited[NodeId >> 5] & Mask)
        return FALSE;
    Visited[NodeId >> 5] |= Mask;
    (*VisitCount)++;

    if (IsTargetPin(Context, NodeId))
        return TRUE;
    if (Depth >= 8 || !DescribeNode(Context, NodeId, &NodeType, &ConnectionCount, &Connections))
        return FALSE;

    /* A capture route continues only through audio selectors and mixers. */
    if (NodeType != 0x02 && NodeType != 0x03)
        return FALSE;

    for (Index = 0; Index < ConnectionCount; ++Index)
    {
        if (HdaRouteReachesPinInternal(Context, DescribeNode, IsTargetPin,
                                       Connections[Index], Depth + 1,
                                       Visited, VisitCount))
            return TRUE;
    }
    return FALSE;
}

static __inline BOOLEAN
HdaRouteReachesPin(
    PVOID Context,
    PHDA_ROUTE_DESCRIBE_NODE DescribeNode,
    PHDA_ROUTE_IS_TARGET_PIN IsTargetPin,
    ULONG NodeId,
    PULONG VisitCount)
{
    ULONG Visited[8] = {0};
    ULONG LocalVisitCount = 0;

    if (!VisitCount)
        VisitCount = &LocalVisitCount;
    else
        *VisitCount = 0;

    return HdaRouteReachesPinInternal(Context, DescribeNode, IsTargetPin,
                                      NodeId, 0, Visited, VisitCount);
}
