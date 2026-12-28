public void LateUpdate()
{
	if (this.m_camera == null)
	{
		return;
	}
	this.m_camera.rect = new Rect(0f, 0f, 1f, 1f);
	this.m_camera.ResetProjectionMatrix();
	Matrix4x4 mat = this.m_camera.projectionMatrix;
	float targetAspect = 1.777778f;
	float currentAspect = (float)Screen.width / (float)Screen.height;
	if (currentAspect < targetAspect)
	{
		float scale = currentAspect / targetAspect;
		mat.m00 *= scale;
		mat.m11 *= scale;
		this.m_camera.projectionMatrix = mat;
	}
}

/*
How to apply:

1. Back up oriDE_Data\Managed\Assembly-CSharp.dll in the game folder.
2. Open that Assembly-CSharp.dll in a C# decompiler that can edit code, such as dnSpy.
3. Search for the class MaintainAspectRatio and open its LateUpdate() function.
4. Right-click the function, choose "Edit Method (C#)", and replace the whole LateUpdate() with the one above.
5. Click Compile, then File > Save Module, and save over the original Assembly-CSharp.dll.
*/
